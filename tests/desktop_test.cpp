#include "core/cursor_theme.h"
#include "core/cursors.h"
#include "core/default_apps.h"
#include "core/desktop_entry.h"
#include "core/external_edits.h"
#include "core/file_io.h"
#include "core/gsettings.h"
#include "core/icon_theme.h"
#include "core/icons.h"
#include "core/ini.h"
#include "core/mime_apps.h"
#include "core/settings_store.h"
#include "core/xdg.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
      ++g_failures;
    }
  }

  void setEnv(std::string_view name, const std::filesystem::path& value) {
    (void)::setenv(std::string(name).c_str(), value.string().c_str(), 1);
  }

  void unsetEnv(std::string_view name) { (void)::unsetenv(std::string(name).c_str()); }

  void writeFile(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
  }

  std::string readFile(const std::filesystem::path& path) {
    std::string text;
    (void)files::readText(path, text, nullptr);
    return text;
  }

  void writeU32(std::string& out, std::uint32_t value) {
    out.push_back(static_cast<char>(value & 0xffU));
    out.push_back(static_cast<char>((value >> 8) & 0xffU));
    out.push_back(static_cast<char>((value >> 16) & 0xffU));
    out.push_back(static_cast<char>((value >> 24) & 0xffU));
  }

  struct XcursorChunk {
    std::uint32_t nominal = 24;
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t hotspotX = 0;
    std::uint32_t hotspotY = 0;
    std::vector<std::uint32_t> pixels;
  };

  std::string makeXcursor(const std::vector<XcursorChunk>& chunks) {
    std::string data = "Xcur";
    writeU32(data, 16);
    writeU32(data, 1);
    writeU32(data, static_cast<std::uint32_t>(chunks.size()));

    std::uint32_t position = 16 + static_cast<std::uint32_t>(chunks.size()) * 12U;
    for (const XcursorChunk& chunk : chunks) {
      writeU32(data, 0xfffd0002U);
      writeU32(data, chunk.nominal);
      writeU32(data, position);
      position += 36U + chunk.width * chunk.height * 4U;
    }

    for (const XcursorChunk& chunk : chunks) {
      writeU32(data, 36);
      writeU32(data, 0xfffd0002U);
      writeU32(data, chunk.nominal);
      writeU32(data, 1);
      writeU32(data, chunk.width);
      writeU32(data, chunk.height);
      writeU32(data, chunk.hotspotX);
      writeU32(data, chunk.hotspotY);
      writeU32(data, 0);
      for (const std::uint32_t pixel : chunk.pixels) {
        writeU32(data, pixel);
      }
    }
    return data;
  }

  std::size_t backupCount() {
    std::error_code ec;
    const std::filesystem::path directory = files::backupDirectory();
    if (!std::filesystem::is_directory(directory, ec) || ec) {
      return 0;
    }
    std::size_t count = 0;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->is_regular_file(ec) && !ec && it->path().extension() == ".bak") {
        ++count;
      }
    }
    return count;
  }

  void testIni() {
    const std::string text =
        "# top\n[Settings]\n# keep\ngtk-icon-theme-name=Adwaita\nother=1\n\n[Other]\nkey=value\n";

    expect(ini::get(text, "Settings", "gtk-icon-theme-name").value_or("") == "Adwaita", "ini reads a key");

    std::string updated = text;
    expect(ini::setKey(updated, "Settings", "gtk-icon-theme-name", "Papirus"), "ini updates a key");
    expect(ini::get(updated, "Settings", "gtk-icon-theme-name").value_or("") == "Papirus", "ini update persists");
    expect(updated.find("# keep") != std::string::npos, "ini update keeps comments");
    expect(!ini::setKey(updated, "Settings", "gtk-icon-theme-name", "Papirus"), "ini update is idempotent");

    std::string appended = text;
    expect(ini::setKey(appended, "Settings", "new-key", "value"), "ini appends a key");
    expect(ini::get(appended, "Settings", "new-key").value_or("") == "value", "ini appended key reads");
    expect(appended.find("new-key=value") < appended.find("[Other]"), "ini appends at section end");

    std::string created = text;
    expect(ini::setKey(created, "New", "key", "value"), "ini creates a section");
    expect(ini::get(created, "New", "key").value_or("") == "value", "ini created section reads");

    std::string removed = text;
    expect(ini::removeKey(removed, "Settings", "gtk-icon-theme-name"), "ini removes a key");
    expect(!ini::get(removed, "Settings", "gtk-icon-theme-name").has_value(), "ini removed key is gone");
    expect(removed.find("# keep") != std::string::npos, "ini removal keeps comments");
    expect(!ini::removeKey(removed, "Settings", "gtk-icon-theme-name"), "ini removal is idempotent");

    std::string commented = "[S]\nkey=old # inline\n";
    expect(ini::setKey(commented, "S", "key", "new"), "ini replaces a commented key");
    expect(commented.find("# inline") == std::string::npos, "ini replacement drops the inline comment");
  }

  void testXdg(const std::filesystem::path& root) {
    const std::filesystem::path home = root / "xdg-home";
    const std::filesystem::path data = root / "xdg-data";
    const std::filesystem::path config = root / "xdg-config";
    const std::filesystem::path system1 = root / "xdg-system1";
    const std::filesystem::path system2 = root / "xdg-system2";

    setEnv("HOME", home);
    setEnv("XDG_DATA_HOME", data);
    setEnv("XDG_CONFIG_HOME", config);
    setEnv("XDG_DATA_DIRS", system1.string() + ":" + system2.string() + ":" + system1.string());
    setEnv("XDG_CONFIG_DIRS", system1.string() + ":" + system2.string());
    setEnv("XCURSOR_PATH", "~/cursors:" + (root / "cursor-abs").string() + ":~/cursors:" + (root / "cursor-other").string());
    setEnv("XDG_CURRENT_DESKTOP", "GNOME:KDE");

    expect(xdg::dataHome() == data, "xdg data home follows XDG_DATA_HOME");
    expect(xdg::configHome() == config, "xdg config home follows XDG_CONFIG_HOME");
    expect(xdg::dataDirs().size() == 2, "xdg data dirs dedupe");
    expect(xdg::configDirs().size() == 2, "xdg config dirs split");

    const std::vector<std::filesystem::path> icons = xdg::iconBaseDirs();
    expect(icons.size() == 4, "icon base dirs count");
    if (icons.size() == 4) {
      expect(icons[0] == data / "icons", "icon base starts with data home");
      expect(icons[1] == home / ".icons", "icon base includes ~/.icons");
      expect(icons[2] == system1 / "icons", "icon base follows data dirs");
      expect(icons[3] == system2 / "icons", "icon base preserves data dir order");
    }

    const std::vector<std::filesystem::path> cursors = xdg::cursorSearchDirs();
    expect(cursors.size() == 3, "cursor path dedupes");
    if (cursors.size() == 3) {
      expect(cursors[0] == home / "cursors", "cursor path expands tilde");
      expect(cursors[1] == root / "cursor-abs", "cursor path keeps absolute entries");
      expect(cursors[2] == root / "cursor-other", "cursor path preserves order");
    }
    expect(xdg::currentDesktops() == std::vector<std::string>{"GNOME", "KDE"}, "current desktops split");

    unsetEnv("XCURSOR_PATH");
    const std::vector<std::filesystem::path> cursorFallback = xdg::cursorSearchDirs();
    expect(cursorFallback.size() == 5, "cursor fallback count");
    if (cursorFallback.size() == 5) {
      expect(cursorFallback[0] == home / ".icons", "cursor fallback starts with ~/.icons");
      expect(cursorFallback[1] == data / "icons", "cursor fallback includes data home");
      expect(cursorFallback[2] == system1 / "icons", "cursor fallback includes data dirs");
      expect(cursorFallback[3] == system2 / "icons", "cursor fallback preserves data dir order");
      expect(cursorFallback[4] == "/usr/share/pixmaps", "cursor fallback ends with pixmaps");
    }

    unsetEnv("XDG_DATA_HOME");
    setEnv("HOME", home);
    expect(xdg::dataHome() == home / ".local" / "share", "data home falls back to HOME");
    expect(xdg::iconBaseDirs().front() == home / ".local" / "share" / "icons", "icon base uses data home fallback");
    setEnv("XDG_DATA_HOME", data);
  }

  void testIconDiscovery(const std::filesystem::path& root) {
    const std::filesystem::path base = root / "icon-base";
    const std::filesystem::path base2 = root / "icon-base2";
    writeFile(
        base / "Test" / "index.theme",
        "[Icon Theme]\nName=\"Test Theme\"\nComment=\"A theme\"\nExample=test\nHidden=false\n"
        "Directories=48x48/apps,32x32/apps,scalable/apps\nScaledDirectories=64x64@2/apps\n"
        "Inherits=Parent, \"Extra\"\n"
    );
    writeFile(base2 / "Test" / "index.theme", "[Icon Theme]\nName=Second\nDirectories=48x48/apps\n");
    writeFile(base / "Parent" / "index.theme", "[Icon Theme]\nName=Parent\nDirectories=48x48/apps\n");
    writeFile(base / "hicolor" / "index.theme", "[Icon Theme]\nName=Hicolor\nDirectories=48x48/apps\n");
    writeFile(base / "Hidden" / "index.theme", "[Icon Theme]\nName=Hidden\nHidden=true\nDirectories=48x48/apps\n");

    writeFile(base / "Test" / "48x48" / "apps" / "foo.png", "png");
    writeFile(base / "Test" / "32x32" / "apps" / "closest.png", "png");
    writeFile(base / "Test" / "scalable" / "apps" / "scalable.svg", "svg");
    writeFile(base / "Test" / "64x64@2" / "apps" / "scaled.png", "png");
    writeFile(base2 / "Test" / "48x48" / "apps" / "duplicate.png", "png");
    writeFile(base / "Parent" / "48x48" / "apps" / "inherited.png", "png");
    writeFile(base / "hicolor" / "48x48" / "apps" / "fallback.png", "png");
    writeFile(base / "pixmaps" / "pix.png", "png");

    writeFile(
        base / "Kde" / "index.theme",
        "[Icon Theme]\nName=KDE Context\n"
        "Directories=apps/24,places/22,mimetypes/16@2x,apps/scalable,symbolic/actions,actions/symbolic\n"
    );
    writeFile(base / "Kde" / "apps" / "24" / "kde-app.png", "png");
    writeFile(base / "Kde" / "places" / "22" / "kde-place.png", "png");
    writeFile(base / "Kde" / "mimetypes" / "16@2x" / "kde-mime.png", "png");
    writeFile(base / "Kde" / "apps" / "scalable" / "kde-scalable.svg", "svg");
    writeFile(base / "Kde" / "symbolic" / "actions" / "kde-symbolic-prefix.svg", "svg");
    writeFile(base / "Kde" / "actions" / "symbolic" / "kde-symbolic-suffix.svg", "svg");

    writeFile(base / "Bare" / "index.theme", "[Icon Theme]\nName=Bare\nDirectories=24,scalable\n");
    writeFile(base / "Bare" / "24" / "apps" / "bare.png", "png");
    writeFile(base / "Bare" / "scalable" / "apps" / "bare-scalable.svg", "svg");

    writeFile(base / "CursorOnly" / "index.theme", "[Icon Theme]\nName=Cursor Only\nInherits=Adwaita\n");
    writeFile(base / "CursorOnly" / "cursors" / "left_ptr", "cursor");

    const std::vector<icon_theme::Theme> catalog = icon_theme::discover({base, base2});
    const auto test = std::ranges::find_if(catalog, [](const icon_theme::Theme& theme) { return theme.id == "Test"; });
    expect(test != catalog.end(), "discovers Test theme");
    if (test != catalog.end()) {
      expect(test->name == "Test Theme", "trims quoted theme name");
      expect(test->comment == "A theme", "trims quoted comment");
      expect(test->example == "test", "reads example");
      expect(!test->hidden, "reads hidden false");
      expect(test->roots.size() == 2, "merges duplicate theme roots");
      expect(test->inherits == std::vector<std::string>{"Parent", "Extra"}, "parses quoted inherits list");
    }
    const auto hidden = std::ranges::find_if(catalog, [](const icon_theme::Theme& theme) { return theme.id == "Hidden"; });
    expect(hidden != catalog.end() && hidden->hidden, "discovers hidden themes");

    expect(
        icon_theme::findIcon(catalog, "Test", "foo", 48, 1) == base / "Test" / "48x48" / "apps" / "foo.png",
        "finds exact icon size"
    );
    expect(
        icon_theme::findIcon(catalog, "Test", "closest", 40, 1) == base / "Test" / "32x32" / "apps" / "closest.png",
        "finds closest icon size"
    );
    expect(
        icon_theme::findIcon(catalog, "Test", "scaled", 32, 2) == base / "Test" / "64x64@2" / "apps" / "scaled.png",
        "finds scaled directory"
    );
    expect(
        icon_theme::findIcon(catalog, "Test", "scalable", 64, 1) == base / "Test" / "scalable" / "apps" / "scalable.svg",
        "finds scalable icon"
    );
    expect(
        icon_theme::findIcon(catalog, "Test", "inherited", 48, 1) == base / "Parent" / "48x48" / "apps" / "inherited.png",
        "follows inherits"
    );
    expect(
        icon_theme::findIcon(catalog, "Test", "fallback", 48, 1) == base / "hicolor" / "48x48" / "apps" / "fallback.png",
        "falls back to hicolor"
    );
    expect(icon_theme::findIcon(catalog, "Test", "pix", 48, 1) == base / "pixmaps" / "pix.png", "falls back to pixmaps");
    expect(!icon_theme::findIcon(catalog, "Test", "missing", 48, 1).has_value(), "missing icon returns nullopt");
    expect(
        icon_theme::findIcon(catalog, "Test", "duplicate", 48, 1) == base2 / "Test" / "48x48" / "apps" / "duplicate.png",
        "merged roots are searchable"
    );

    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-app", 24, 1) == base / "Kde" / "apps" / "24" / "kde-app.png",
        "finds KDE context-first size directory"
    );
    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-place", 24, 1) == base / "Kde" / "places" / "22" / "kde-place.png",
        "finds KDE context-first closest size"
    );
    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-mime", 16, 2)
            == base / "Kde" / "mimetypes" / "16@2x" / "kde-mime.png",
        "finds KDE context-first scaled directory"
    );
    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-scalable", 64, 1)
            == base / "Kde" / "apps" / "scalable" / "kde-scalable.svg",
        "finds context then scalable entry"
    );
    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-symbolic-prefix", 24, 1)
            == base / "Kde" / "symbolic" / "actions" / "kde-symbolic-prefix.svg",
        "finds symbolic then context entry"
    );
    expect(
        icon_theme::findIcon(catalog, "Kde", "kde-symbolic-suffix", 24, 1)
            == base / "Kde" / "actions" / "symbolic" / "kde-symbolic-suffix.svg",
        "finds context then symbolic entry"
    );
    expect(
        icon_theme::findIcon(catalog, "Bare", "bare", 24, 1) == base / "Bare" / "24" / "apps" / "bare.png",
        "finds bare size directory"
    );
    expect(
        icon_theme::findIcon(catalog, "Bare", "bare-scalable", 64, 1)
            == base / "Bare" / "scalable" / "apps" / "bare-scalable.svg",
        "finds bare scalable directory"
    );
    expect(
        std::ranges::none_of(catalog, [](const icon_theme::Theme& theme) { return theme.id == "CursorOnly"; }),
        "cursor-only theme is not discovered as an icon theme"
    );
    if (test != catalog.end()) {
      expect(
          icon_theme::findIconInTheme(*test, "foo", 48, 1) == base / "Test" / "48x48" / "apps" / "foo.png",
          "findIconInTheme finds an own icon"
      );
      expect(
          !icon_theme::findIconInTheme(*test, "inherited", 48, 1).has_value(),
          "findIconInTheme does not follow inherits"
      );
    }
  }

  void testExternalEdits(const std::filesystem::path& root) {
    const std::filesystem::path directory = root / "external";
    const std::filesystem::path first = directory / "a" / "settings.ini";
    const std::filesystem::path second = directory / "b" / "settings.ini";
    writeFile(first, "[S]\na=1\n");
    writeFile(second, "[S]\na=1\n");

    const std::size_t before = backupCount();
    const settings::FileEditResult grouped = settings::applyFileEdits({
        {.path = first, .section = "S", .key = "a", .value = "2"},
        {.path = first, .section = "S", .key = "b", .value = "3"},
    });
    expect(grouped.ok, "external edit succeeds");
    expect(grouped.written.size() == 1, "external edit groups one file");
    expect(readFile(first).find("a=2") != std::string::npos, "external edit writes first key");
    expect(readFile(first).find("b=3") != std::string::npos, "external edit writes second key");
    expect(backupCount() == before + 1, "external edit creates one backup");

    const settings::FileEditResult distinct = settings::applyFileEdits({
        {.path = first, .section = "S", .key = "a", .value = "4"},
        {.path = second, .section = "S", .key = "a", .value = "5"},
    });
    expect(distinct.ok, "same-basename external edits succeed");
    expect(distinct.written.size() == 2, "same-basename edits write both files");
    expect(backupCount() == before + 2, "same-basename edits create distinct backups");

    const std::filesystem::path target = directory / "symlink-target.ini";
    const std::filesystem::path link = directory / "symlink.ini";
    writeFile(target, "[S]\na=1\n");
    std::error_code ec;
    std::filesystem::create_symlink(target, link, ec);
    expect(!ec, "creates symlink fixture");
    const settings::FileEditResult symlink = settings::applyFileEdits({
        {.path = link, .section = "S", .key = "a", .value = "2"},
    });
    expect(symlink.ok, "external edit follows a safe symlink");
    expect(std::filesystem::is_symlink(link), "external edit preserves symlink");
    expect(readFile(target).find("a=2") != std::string::npos, "external edit writes symlink target");

    const std::filesystem::path readOnly = directory / "read-only.ini";
    writeFile(readOnly, "[S]\na=1\n");
    std::filesystem::permissions(readOnly, std::filesystem::perms::owner_read, std::filesystem::perm_options::replace);
    const settings::FileEditResult denied = settings::applyFileEdits({
        {.path = readOnly, .section = "S", .key = "a", .value = "2"},
    });
    expect(!denied.ok, "read-only preflight fails");
    expect(!denied.error.empty(), "read-only preflight reports an error");
    expect(readFile(readOnly).find("a=1") != std::string::npos, "read-only file is untouched");
    std::filesystem::permissions(
        readOnly,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace
    );
  }

  const settings::FileEdit* findEdit(
      const std::vector<settings::FileEdit>& edits, const std::filesystem::path& path
  ) {
    const auto found = std::ranges::find_if(edits, [&path](const settings::FileEdit& edit) { return edit.path == path; });
    return found == edits.end() ? nullptr : &*found;
  }

  const settings::FileEdit* findEditKey(
      const std::vector<settings::FileEdit>& edits, const std::filesystem::path& path, std::string_view key
  ) {
    const auto found = std::ranges::find_if(edits, [&path, key](const settings::FileEdit& edit) {
      return edit.path == path && edit.key == key;
    });
    return found == edits.end() ? nullptr : &*found;
  }

  void testIconEdits(const std::filesystem::path& root) {
    const std::filesystem::path config = root / "icon-config";
    setEnv("XDG_CONFIG_HOME", config);
    setEnv("QT_QPA_PLATFORMTHEME", "qt5ct");

    const std::filesystem::path gtk3 = config / "gtk-3.0" / "settings.ini";
    const std::filesystem::path gtk4 = config / "gtk-4.0" / "settings.ini";
    const std::filesystem::path qt5 = config / "qt5ct" / "qt5ct.conf";
    const std::filesystem::path qt6 = config / "qt6ct" / "qt6ct.conf";
    const std::filesystem::path kde = config / "kdeglobals";
    writeFile(gtk3, "[Settings]\n");
    writeFile(gtk4, "[Settings]\n");
    writeFile(qt5, "[Appearance]\n");
    writeFile(qt6, "[Appearance]\n");
    writeFile(kde, "[Icons]\n");

    const std::vector<icon_theme::Theme> catalog{
        {.id = "Papirus", .name = "Papirus"},
    };
    icons::Draft setDraft{.theme = "Papirus", .loadedTheme = "Adwaita"};
    expect(setDraft.dirty(), "icon draft is dirty after a selection");
    expect(!icons::validate(setDraft, catalog).has_value(), "installed icon theme validates");
    expect(icons::validate(icons::Draft{.theme = "Missing"}, catalog).has_value(), "missing icon theme is rejected");

    const std::vector<icons::Target> targets = icons::targets();
    expect(targets.size() == 5, "detects GTK, Qt and KDE targets");
    const std::vector<settings::FileEdit> edits = icons::fileEdits(setDraft);
    expect(edits.size() == 5, "icon edits include every target");
    for (const std::filesystem::path& path : {gtk3, gtk4, qt5, qt6, kde}) {
      const settings::FileEdit* edit = findEdit(edits, path);
      expect(edit != nullptr && edit->value.has_value() && *edit->value == "Papirus", "icon edit writes the theme");
    }
    const settings::FileEdit* gtk3Edit = findEdit(edits, gtk3);
    expect(gtk3Edit != nullptr && gtk3Edit->section == "Settings" && gtk3Edit->key == "gtk-icon-theme-name", "GTK edit shape");
    const settings::FileEdit* kdeEdit = findEdit(edits, kde);
    expect(kdeEdit != nullptr && kdeEdit->section == "Icons" && kdeEdit->key == "Theme", "KDE edit shape");

    const std::vector<gsettings::Edit> gsettings = icons::gsettingsEdits(setDraft);
    expect(gsettings.size() == 1 && gsettings[0].value.has_value() && *gsettings[0].value == "Papirus", "GSettings set edit");

    icons::Draft resetDraft{.theme = "", .loadedTheme = "Papirus", .resetRequested = true};
    const std::vector<settings::FileEdit> resetEdits = icons::fileEdits(resetDraft);
    expect(!resetEdits.empty(), "reset generates file edits");
    for (const settings::FileEdit& edit : resetEdits) {
      expect(!edit.value.has_value(), "reset removes file keys");
    }
    const std::vector<gsettings::Edit> resetGsettings = icons::gsettingsEdits(resetDraft);
    expect(resetGsettings.size() == 1 && !resetGsettings[0].value.has_value(), "reset clears GSettings");

    const icons::Draft empty;
    expect(!empty.dirty(), "empty icon draft is clean");
    expect(icons::fileEdits(empty).empty(), "empty icon draft generates no file edits");
    expect(icons::gsettingsEdits(empty).empty(), "empty icon draft generates no GSettings edits");

    std::filesystem::remove(kde);
    std::filesystem::remove(qt5);
    const std::vector<settings::FileEdit> detected = icons::fileEdits(setDraft);
    expect(findEdit(detected, qt5) != nullptr, "Qt platform env includes missing qt5ct config");
    expect(findEdit(detected, kde) == nullptr, "missing kdeglobals is skipped");
  }

  void testCursorThemes(const std::filesystem::path& root) {
    const std::filesystem::path base = root / "cursor-base";
    const std::filesystem::path base2 = root / "cursor-base2";
    writeFile(
        base / "Test" / "index.theme",
        "[Icon Theme]\nName=\"Cursor Theme\"\nInherits=Parent, \"Other\"\n"
    );
    writeFile(base2 / "Test" / "index.theme", "[Icon Theme]\nName=Second\n");
    writeFile(base / "Test" / "cursors" / "left_ptr", "cursor");
    writeFile(base2 / "Test" / "cursors" / "xterm", "cursor");
    writeFile(base / "Test" / "cursors" / "default", "cursor");
    writeFile(base / "Parent" / "index.theme", "[Icon Theme]\nName=Parent\n");
    writeFile(base / "Parent" / "cursors" / "parent-only", "cursor");
    writeFile(base / "NoCursors" / "index.theme", "[Icon Theme]\nName=No Cursors\n");
    writeFile(base / "NoIndex" / "cursors" / "left_ptr", "cursor");
    writeFile(base / "Bare" / "index.theme", "[Icon Theme]\nName=Bare\n");
    writeFile(base / "Bare" / "cursors" / "only", "cursor");

    const std::vector<cursor_theme::Theme> themes = cursor_theme::discover({base, base2});
    const auto test = std::ranges::find_if(themes, [](const cursor_theme::Theme& theme) { return theme.id == "Test"; });
    expect(test != themes.end(), "discovers cursor theme");
    if (test != themes.end()) {
      expect(test->name == "Cursor Theme", "reads quoted cursor theme name");
      expect(test->roots.size() == 2, "merges duplicate cursor roots");
      expect(test->inherits == std::vector<std::string>{"Parent", "Other"}, "parses cursor inherits");
    }
    expect(
        std::ranges::none_of(themes, [](const cursor_theme::Theme& theme) { return theme.id == "NoCursors"; }),
        "directories without cursors are ignored"
    );
    const auto noIndex = std::ranges::find_if(themes, [](const cursor_theme::Theme& theme) { return theme.id == "NoIndex"; });
    expect(noIndex != themes.end() && noIndex->name == "NoIndex", "cursor theme without index.theme falls back to ID");

    expect(
        cursor_theme::findCursor(themes, "Test", "left_ptr") == base / "Test" / "cursors" / "left_ptr",
        "finds cursor in theme"
    );
    expect(
        cursor_theme::findCursor(themes, "Test", "parent-only") == base / "Parent" / "cursors" / "parent-only",
        "follows cursor inherits"
    );
    expect(
        cursor_theme::findCursor(themes, "Test", "missing") == base / "Test" / "cursors" / "default",
        "falls back to default cursor"
    );
    expect(!cursor_theme::findCursor(themes, "Bare", "missing").has_value(), "missing cursor returns nullopt");
  }

  void testXcursorLoad(const std::filesystem::path& root) {
    const std::filesystem::path path = root / "preview.cursor";
    const std::vector<XcursorChunk> chunks{
        XcursorChunk{
            .nominal = 24,
            .width = 1,
            .height = 1,
            .hotspotX = 0,
            .hotspotY = 0,
            .pixels = {0xff102030U},
        },
        XcursorChunk{
            .nominal = 48,
            .width = 4,
            .height = 4,
            .hotspotX = 2,
            .hotspotY = 3,
            .pixels = std::vector<std::uint32_t>(16, 0x80402010U),
        },
        XcursorChunk{
            .nominal = 24,
            .width = 1,
            .height = 1,
            .hotspotX = 0,
            .hotspotY = 0,
            .pixels = {0xff0000ffU},
        },
    };
    const std::string data = makeXcursor(chunks);
    writeFile(path, data);

    const std::optional<cursor_theme::Image> exact = cursor_theme::load(path, 24);
    expect(exact.has_value(), "loads exact cursor size");
    if (exact.has_value()) {
      expect(exact->width == 1 && exact->height == 1, "exact cursor dimensions");
      expect(exact->rgba.size() == 4, "exact cursor RGBA size");
      if (exact->rgba.size() == 4) {
        expect(
            exact->rgba[0] == 16 && exact->rgba[1] == 32 && exact->rgba[2] == 48 && exact->rgba[3] == 255,
            "exact cursor RGBA bytes"
        );
      }
    }

    const std::optional<cursor_theme::Image> tie = cursor_theme::load(path, 36);
    expect(tie.has_value(), "loads nearest cursor size");
    if (tie.has_value()) {
      expect(tie->width == 4 && tie->height == 4, "tie chooses larger cursor image");
      expect(tie->hotspotX == 2 && tie->hotspotY == 3, "cursor hotspot");
      expect(tie->rgba.size() == 64, "cursor RGBA size");
      if (tie->rgba.size() >= 4) {
        expect(
            tie->rgba[0] == 128 && tie->rgba[1] == 64 && tie->rgba[2] == 32 && tie->rgba[3] == 128,
            "premultiplied cursor pixels are un-premultiplied"
        );
      }
    }

    writeFile(root / "bad.cursor", "not a cursor");
    expect(!cursor_theme::load(root / "bad.cursor", 24).has_value(), "bad cursor magic is rejected");
    writeFile(root / "truncated.cursor", data.substr(0, 16));
    expect(!cursor_theme::load(root / "truncated.cursor", 24).has_value(), "truncated cursor is rejected");
  }

  void testCursorEdits(const std::filesystem::path& root) {
    const std::filesystem::path config = root / "cursor-config";
    setEnv("XDG_CONFIG_HOME", config);
    const std::filesystem::path gtk3 = config / "gtk-3.0" / "settings.ini";
    const std::filesystem::path gtk4 = config / "gtk-4.0" / "settings.ini";
    writeFile(gtk3, "[Settings]\n");
    writeFile(gtk4, "[Settings]\n");

    const std::vector<cursor_theme::Theme> catalog{
        {.id = "CursorTheme", .name = "Cursor Theme"},
    };
    cursors::Draft setDraft{.theme = "CursorTheme", .size = 32, .loadedTheme = "Old", .loadedSize = 24};
    expect(setDraft.dirty(), "cursor draft is dirty after a selection");
    expect(!cursors::validate(setDraft, catalog).has_value(), "installed cursor theme validates");
    expect(cursors::validate(cursors::Draft{.theme = "Missing"}, catalog).has_value(), "missing cursor theme is rejected");
    expect(cursors::validate(cursors::Draft{.size = 0}, catalog).has_value(), "cursor size 0 is rejected");
    expect(cursors::validate(cursors::Draft{.size = 513}, catalog).has_value(), "cursor size 513 is rejected");

    expect(cursors::targets().size() == 2, "cursor targets are GTK 3 and GTK 4");
    const std::vector<settings::FileEdit> edits = cursors::fileEdits(setDraft);
    expect(edits.size() == 4, "cursor edits cover both GTK files and keys");
    for (const std::filesystem::path& path : {gtk3, gtk4}) {
      const settings::FileEdit* theme = findEditKey(edits, path, "gtk-cursor-theme-name");
      const settings::FileEdit* size = findEditKey(edits, path, "gtk-cursor-theme-size");
      expect(theme != nullptr && theme->value.has_value() && *theme->value == "CursorTheme", "cursor theme edit");
      expect(size != nullptr && size->value.has_value() && *size->value == "32", "cursor size edit");
    }

    const std::vector<gsettings::Edit> gsettings = cursors::gsettingsEdits(setDraft);
    expect(gsettings.size() == 2, "cursor GSettings edits are theme and size");
    if (gsettings.size() == 2) {
      expect(gsettings[0].value.has_value() && *gsettings[0].value == "CursorTheme", "cursor GSettings theme");
      expect(gsettings[1].isInt && gsettings[1].intValue.has_value() && *gsettings[1].intValue == 32, "cursor GSettings size");
    }

    const cursors::Draft resetTheme{
        .theme = "",
        .size = 32,
        .loadedTheme = "CursorTheme",
        .loadedSize = 24,
        .resetTheme = true,
    };
    const std::vector<settings::FileEdit> themeReset = cursors::fileEdits(resetTheme);
    for (const std::filesystem::path& path : {gtk3, gtk4}) {
      const settings::FileEdit* theme = findEditKey(themeReset, path, "gtk-cursor-theme-name");
      const settings::FileEdit* size = findEditKey(themeReset, path, "gtk-cursor-theme-size");
      expect(theme != nullptr && !theme->value.has_value(), "theme-only reset removes theme key");
      expect(size != nullptr && size->value.has_value() && *size->value == "32", "theme-only reset keeps size");
    }
    const std::vector<gsettings::Edit> themeResetSettings = cursors::gsettingsEdits(resetTheme);
    expect(themeResetSettings.size() == 2 && !themeResetSettings[0].value.has_value(), "theme-only GSettings reset");

    const cursors::Draft resetAll{.resetAll = true};
    const std::vector<settings::FileEdit> allReset = cursors::fileEdits(resetAll);
    expect(allReset.size() == 4, "full cursor reset edits both GTK files");
    for (const settings::FileEdit& edit : allReset) {
      expect(!edit.value.has_value(), "full cursor reset removes keys");
    }
    const std::vector<gsettings::Edit> allResetSettings = cursors::gsettingsEdits(resetAll);
    expect(allResetSettings.size() == 2, "full cursor reset uses two GSettings edits");
    if (allResetSettings.size() == 2) {
      expect(!allResetSettings[0].value.has_value(), "full reset clears cursor theme");
      expect(allResetSettings[1].isInt && !allResetSettings[1].intValue.has_value(), "full reset clears cursor size");
    }

    const cursors::Draft empty;
    expect(!empty.dirty(), "empty cursor draft is clean");
    expect(cursors::fileEdits(empty).empty(), "empty cursor draft generates no file edits");
    expect(cursors::gsettingsEdits(empty).empty(), "empty cursor draft generates no GSettings edits");
  }

  void testCombinedExternalEdits(const std::filesystem::path& root) {
    const std::filesystem::path config = root / "combined-config";
    setEnv("XDG_CONFIG_HOME", config);
    unsetEnv("QT_QPA_PLATFORMTHEME");
    const std::filesystem::path gtk3 = config / "gtk-3.0" / "settings.ini";
    const std::filesystem::path gtk4 = config / "gtk-4.0" / "settings.ini";
    writeFile(gtk3, "[Settings]\n");
    writeFile(gtk4, "[Settings]\n");

    const icons::Draft iconDraft{.theme = "IconTheme", .loadedTheme = "OldIcon"};
    const cursors::Draft cursorDraft{
        .theme = "CursorTheme",
        .size = 32,
        .loadedTheme = "OldCursor",
        .loadedSize = 24,
    };
    desktop_entry::Catalog appCatalog;
    appCatalog.apps.push_back(desktop_entry::App{
        .id = "Browser.desktop",
        .name = "Browser",
        .mimeTypes = {"x-scheme-handler/https", "text/html"},
    });
    appCatalog.byId.emplace("Browser.desktop", 0);
    default_apps::Draft appDraft;
    appDraft.loadedChoices["browser"] = std::nullopt;
    appDraft.choose("browser", std::string("Browser.desktop"));

    std::vector<settings::FileEdit> edits = icons::fileEdits(iconDraft);
    const std::vector<settings::FileEdit> cursorEdits = cursors::fileEdits(cursorDraft);
    edits.insert(edits.end(), cursorEdits.begin(), cursorEdits.end());
    const std::vector<settings::FileEdit> appEdits = default_apps::fileEdits(appDraft, appCatalog);
    edits.insert(edits.end(), appEdits.begin(), appEdits.end());

    const std::size_t before = backupCount();
    const settings::FileEditResult result = settings::applyFileEdits(edits);
    expect(result.ok, "combined icon, cursor and default-app edits succeed");
    expect(result.written.size() == 3, "combined edits write GTK files and mimeapps once");
    expect(backupCount() == before + 2, "combined edits back up each existing GTK file once");
    const std::string content = readFile(gtk3);
    expect(content.find("gtk-icon-theme-name=IconTheme") != std::string::npos, "combined edits write icon theme");
    expect(content.find("gtk-cursor-theme-name=CursorTheme") != std::string::npos, "combined edits write cursor theme");
    expect(content.find("gtk-cursor-theme-size=32") != std::string::npos, "combined edits write cursor size");
    const std::string mimeapps = readFile(config / "mimeapps.list");
    expect(
        mimeapps.find("x-scheme-handler/https=Browser.desktop") != std::string::npos,
        "combined edits write default app primary MIME"
    );
    expect(
        mimeapps.find("text/html=Browser.desktop") != std::string::npos,
        "combined edits write default app secondary MIME"
    );
  }

  void testCursorEffective(const std::filesystem::path& root) {
    std::string error;
    settings::Store saved(root / "cursor-effective-saved.toml");
    expect(saved.load(&error), "saved cursor store loads");
    saved.setString("input.cursor.theme", "Adwaita");
    saved.setInt("input.cursor.size", 32);
    expect(saved.save(&error), "saved cursor store saves");

    settings::Store staged(root / "cursor-effective-staged.toml");
    expect(staged.load(&error), "staged cursor store loads");
    staged.setString("input.cursor.theme", "Adwaita");
    staged.setInt("input.cursor.size", 32);

    umbriel::State state;
    state.cursor = umbriel::Cursor{.theme = "Breeze", .size = 24};

    const cursors::Effective effective = cursors::effective(staged, state, &saved);
    expect(effective.liveKnown, "live cursor is known");
    expect(effective.liveTheme == "Breeze", "live cursor theme ignores the managed store");
    expect(effective.liveSize == 24, "live cursor size ignores the managed store");
    expect(effective.liveThemeSource == "Umbriel", "live cursor theme source is Umbriel");
    expect(effective.liveSizeSource == "Umbriel", "live cursor size source is Umbriel");
    expect(effective.theme == "Adwaita" && effective.themeSource == "Managed",
           "selected cursor baseline stays managed-store-first");
    expect(effective.themeShadowed, "saved cursor theme is shadowed by the live value");
    expect(effective.sizeShadowed, "saved cursor size is shadowed by the live value");

    settings::Store sameSaved(root / "cursor-effective-same.toml");
    expect(sameSaved.load(&error), "same saved cursor store loads");
    sameSaved.setString("input.cursor.theme", "Breeze");
    sameSaved.setInt("input.cursor.size", 24);
    expect(sameSaved.save(&error), "same saved cursor store saves");
    settings::Store emptyStaged(root / "cursor-effective-empty.toml");
    expect(emptyStaged.load(&error), "empty staged cursor store loads");
    const cursors::Effective same = cursors::effective(emptyStaged, state, &sameSaved);
    expect(!same.themeShadowed && !same.sizeShadowed, "matching saved cursor values are not shadowed");
    expect(same.theme == "Breeze" && same.size == 24, "unmanaged cursor baseline follows the live value");

    umbriel::State unknownState;
    const cursors::Effective unknown = cursors::effective(emptyStaged, unknownState, &saved);
    expect(!unknown.liveKnown, "live cursor is unknown without Umbriel cursor state");
    expect(!unknown.themeShadowed && !unknown.sizeShadowed, "unknown live cursor makes no shadow claim");
  }

  void testCursorStore(const std::filesystem::path& root) {
    cursors::Draft draft;
    draft.loadedTheme = "Loaded";
    draft.loadedSize = 28;
    draft.theme = "Loaded";
    draft.size = 28;
    expect(!draft.dirty(), "cursor draft starts clean");
    draft.theme = "Next";
    expect(draft.dirty(), "cursor theme change is dirty");
    draft.markApplied();
    expect(!draft.dirty() && draft.loadedTheme == "Next", "cursor markApplied clears theme changes");
    draft.resetThemeOnly();
    expect(draft.dirty() && draft.resetTheme && !draft.resetAll, "cursor theme reset is staged");
    draft.discard();
    expect(!draft.dirty() && draft.theme == "Next" && draft.size == 28, "cursor discard restores loaded values");
    draft.size = 32;
    expect(draft.dirty(), "cursor size change is dirty");
    draft.markApplied();
    expect(!draft.dirty() && draft.loadedSize == 32, "cursor markApplied clears size changes");
    draft.resetAllValues();
    expect(
        draft.dirty() && draft.resetAll && draft.resetTheme && draft.size == 24 && draft.theme.empty(),
        "cursor resetAll stages both values"
    );
    draft.setSize(36);
    expect(
        draft.dirty() && !draft.resetAll && draft.resetTheme && draft.size == 36,
        "cursor size change cancels resetAll but keeps the theme reset"
    );
    draft.discard();
    expect(
        !draft.dirty() && !draft.resetAll && !draft.resetTheme && draft.theme == "Next" && draft.size == 32,
        "cursor discard clears reset flags"
    );

    const std::filesystem::path path = root / "cursor-store.toml";
    settings::Store store(path);
    std::string error;
    expect(store.load(&error), "cursor store loads");

    const cursors::Draft sparse{.theme = "Same", .size = 32, .loadedTheme = "Same", .loadedSize = 24};
    cursors::applyToStore(store, sparse);
    expect(!store.contains("input.cursor.theme"), "sparse cursor store does not pin an unchanged theme");
    const toml::node* size = store.get("input.cursor.size");
    expect(size != nullptr && size->value<int>().value_or(0) == 32, "sparse cursor store writes changed size");

    settings::Store themeChange(root / "cursor-theme-change.toml");
    expect(themeChange.load(&error), "cursor theme-change store loads");
    cursors::applyToStore(
        themeChange,
        cursors::Draft{.theme = "New", .size = 24, .loadedTheme = "Old", .loadedSize = 24}
    );
    const toml::node* changedTheme = themeChange.get("input.cursor.theme");
    expect(
        changedTheme != nullptr && changedTheme->value<std::string>().value_or("") == "New",
        "cursor store writes a changed theme"
    );
    expect(!themeChange.contains("input.cursor.size"), "cursor store does not pin an unchanged size");

    settings::Store reset(path);
    expect(reset.load(&error), "cursor reset store loads");
    reset.setString("input.cursor.theme", "Old");
    reset.setInt("input.cursor.size", 40);
    cursors::applyToStore(reset, cursors::Draft{.resetAll = true});
    expect(!reset.contains("input.cursor.theme") && !reset.contains("input.cursor.size"), "cursor full reset removes keys");

    settings::Store theme(path);
    expect(theme.load(&error), "cursor theme store loads");
    theme.setInt("input.cursor.size", 24);
    cursors::applyToStore(
        theme,
        cursors::Draft{.theme = "", .size = 24, .loadedTheme = "Old", .loadedSize = 24, .resetTheme = true}
    );
    expect(!theme.contains("input.cursor.theme"), "cursor theme reset does not pin a theme");

    settings::Store resize(root / "cursor-resize.toml");
    expect(resize.load(&error), "cursor resize store loads");
    resize.setString("input.cursor.theme", "Old");
    resize.setInt("input.cursor.size", 24);
    cursors::Draft resizeDraft{.theme = "Old", .size = 24, .loadedTheme = "Old", .loadedSize = 24};
    resizeDraft.resetAllValues();
    resizeDraft.setSize(36);
    cursors::applyToStore(resize, resizeDraft);
    expect(!resize.contains("input.cursor.theme"), "reset plus resize removes theme");
    const toml::node* resized = resize.get("input.cursor.size");
    expect(resized != nullptr && resized->value<int>().value_or(0) == 36, "reset plus resize writes size");

    settings::Store revert(root / "cursor-revert.toml");
    expect(revert.load(&error), "cursor revert store loads");
    revert.setString("input.cursor.theme", "Staged");
    revert.setInt("input.cursor.size", 40);
    cursors::applyToStore(
        revert,
        cursors::Draft{.theme = "Loaded", .size = 36, .loadedTheme = "Loaded", .loadedSize = 24}
    );
    const toml::node* revertedSize = revert.get("input.cursor.size");
    expect(
        !revert.contains("input.cursor.theme") && revertedSize != nullptr
            && revertedSize->value<int>().value_or(0) == 36,
        "cursor draft reverting theme removes a previously staged theme while writing size"
    );

    const std::filesystem::path effectivePath = root / "cursor-effective.toml";
    settings::Store effectiveStore(effectivePath);
    expect(effectiveStore.load(&error), "effective cursor store loads");
    umbriel::State state;
    state.cursor = umbriel::Cursor{.theme = "UmbrielTheme", .size = 32};
    setEnv("XCURSOR_THEME", "EnvTheme");
    setEnv("XCURSOR_SIZE", "48");
    const cursors::Effective stateEffective = cursors::effective(effectiveStore, state);
    expect(stateEffective.theme == "UmbrielTheme" && stateEffective.themeSource == "Umbriel", "Umbriel cursor theme priority");
    expect(stateEffective.size == 32 && stateEffective.sizeSource == "Umbriel", "Umbriel cursor size priority");

    effectiveStore.setString("input.cursor.theme", "ManagedTheme");
    effectiveStore.setInt("input.cursor.size", 40);
    const cursors::Effective managedEffective = cursors::effective(effectiveStore, state);
    expect(
        managedEffective.theme == "ManagedTheme" && managedEffective.themeSource == "Managed",
        "managed cursor theme priority"
    );
    expect(managedEffective.size == 40 && managedEffective.sizeSource == "Managed", "managed cursor size priority");
  }

  void testDesktopEntry(const std::filesystem::path& root) {
    const std::filesystem::path first = root / "app-dirs" / "first";
    const std::filesystem::path second = root / "app-dirs" / "second";
    writeFile(
        first / "vendor" / "foo.desktop",
        "[Desktop Entry]\nType=Application\nName=Foo App\nGenericName=Foo\nIcon=foo\n"
        "MimeType=text/plain;image/png;\n"
    );
    writeFile(first / "dup.desktop", "[Desktop Entry]\nType=Application\nName=High\n");
    writeFile(second / "dup.desktop", "[Desktop Entry]\nType=Application\nName=Low\n");
    writeFile(first / "hidden.desktop", "[Desktop Entry]\nType=Application\nName=Hidden\nHidden=true\n");
    writeFile(second / "hidden.desktop", "[Desktop Entry]\nType=Application\nName=Visible\n");
    writeFile(first / "nodisplay.desktop", "[Desktop Entry]\nType=Application\nName=No Display\nNoDisplay=true\n");
    writeFile(first / "wrong.desktop", "[Desktop Entry]\nType=Link\nName=Wrong\n");
    writeFile(first / "noname.desktop", "[Desktop Entry]\nType=Application\n");

    const desktop_entry::Catalog catalog = desktop_entry::discover({first, second});
    const desktop_entry::App* nested = desktop_entry::find(catalog, "vendor-foo.desktop");
    expect(nested != nullptr, "discovers nested desktop ID");
    if (nested != nullptr) {
      expect(nested->name == "Foo App", "reads desktop name");
      expect(nested->genericName == "Foo", "reads generic name");
      expect(nested->icon == "foo", "reads desktop icon");
      expect(nested->mimeTypes == std::vector<std::string>{"text/plain", "image/png"}, "parses MIME types");
    }

    const desktop_entry::App* duplicate = desktop_entry::find(catalog, "dup.desktop");
    expect(duplicate != nullptr && duplicate->name == "High", "higher-precedence duplicate wins");
    expect(desktop_entry::find(catalog, "hidden.desktop") == nullptr, "Hidden desktop entry suppresses lower file");
    const desktop_entry::App* noDisplay = desktop_entry::find(catalog, "nodisplay.desktop");
    expect(noDisplay != nullptr && noDisplay->noDisplay, "NoDisplay entry is kept with flag");
    expect(desktop_entry::find(catalog, "wrong.desktop") == nullptr, "non-Application desktop entry is skipped");
    const desktop_entry::App* noName = desktop_entry::find(catalog, "noname.desktop");
    expect(noName != nullptr && noName->name == "noname.desktop", "desktop name falls back to ID");
    expect(!catalog.apps.empty() && !catalog.apps.front().noDisplay, "visible apps sort before NoDisplay");
  }

  void testMimeApps(const std::filesystem::path& root) {
    const std::filesystem::path configHome = root / "mime-config";
    const std::filesystem::path configDir = root / "mime-etc";
    const std::filesystem::path dataHome = root / "mime-data";
    const std::filesystem::path dataDir = root / "mime-system";
    setEnv("XDG_CONFIG_HOME", configHome);
    setEnv("XDG_CONFIG_DIRS", configDir);
    setEnv("XDG_DATA_HOME", dataHome);
    setEnv("XDG_DATA_DIRS", dataDir);
    setEnv("XDG_CURRENT_DESKTOP", "GNOME");

    writeFile(
        configHome / "gnome-mimeapps.list",
        "[Default Applications]\ntext/html=desktop.desktop\ntext/plain=desktop.desktop\n"
    );
    writeFile(
        configHome / "mimeapps.list",
        "# keep this comment\n[Default Applications]\ntext/plain=foo.desktop\ntext/html=html.desktop\n"
        "[Added Associations]\ntext/plain=foo.desktop;\n"
        "[Removed Associations]\ntext/plain=bar.desktop;removed.desktop;\n"
        "[Other]\nuntouched=yes\n"
    );
    writeFile(
        configDir / "mimeapps.list",
        "[Default Applications]\ntext/plain=bar.desktop;\n[Added Associations]\ntext/plain=lower.desktop;\n"
    );

    desktop_entry::Catalog catalog;
    const auto add = [&catalog](std::string id, std::string name, std::vector<std::string> mimes) {
      const std::size_t index = catalog.apps.size();
      catalog.apps.push_back(desktop_entry::App{
          .id = std::move(id),
          .name = std::move(name),
          .mimeTypes = std::move(mimes),
      });
      catalog.byId.emplace(catalog.apps[index].id, index);
    };
    add("foo.desktop", "Foo", {"text/plain"});
    add("bar.desktop", "Bar", {"text/plain"});
    add("desktop.desktop", "Desktop", {"text/plain"});
    add("lower.desktop", "Lower", {"text/plain"});
    add("removed.desktop", "Removed", {"text/plain"});
    add("html.desktop", "Html", {"text/html"});
    add("image.desktop", "Image", {"image/png"});

    expect(mime_apps::writablePath() == configHome / "mimeapps.list", "writable mimeapps path");
    expect(mime_apps::explicitDefault("text/plain").value_or("") == "foo.desktop", "explicit default reads writable file");
    expect(mime_apps::explicitDefault("text/html").value_or("") == "html.desktop", "missing trailing semicolon is accepted");
    expect(!mime_apps::desktopSpecificFiles().empty(), "desktop-specific mimeapps files are detected");
    expect(
        mime_apps::effectiveDefault("text/plain", catalog).value_or("") == "desktop.desktop",
        "desktop-specific default wins effective resolution"
    );
    expect(
        mime_apps::effectiveDefault("image/png", catalog).value_or("") == "image.desktop",
        "effective default falls back to MIME associations"
    );

    const std::vector<std::string> associations = mime_apps::associationsFor("text/plain", catalog);
    expect(std::ranges::find(associations, "foo.desktop") != associations.end(), "added association is included");
    expect(std::ranges::find(associations, "lower.desktop") != associations.end(), "lower added association merges");
    expect(std::ranges::find(associations, "bar.desktop") == associations.end(), "removed association is excluded");
    expect(std::ranges::find(associations, "removed.desktop") == associations.end(), "removed app is excluded");
    expect(std::ranges::find(associations, "desktop.desktop") != associations.end(), "MIME association is included");

    const settings::FileEditResult changed = settings::applyFileEdits({
        mime_apps::fileEdits("text/plain", std::string("new.desktop")),
    });
    expect(changed.ok, "mimeapps set edit succeeds");
    std::string text = readFile(configHome / "mimeapps.list");
    expect(text.find("# keep this comment") != std::string::npos, "mimeapps edit keeps comments");
    expect(text.find("text/plain=new.desktop") != std::string::npos, "mimeapps edit writes default");
    expect(text.find("untouched=yes") != std::string::npos, "mimeapps edit keeps unrelated sections");

    const settings::FileEditResult removed = settings::applyFileEdits({
        mime_apps::fileEdits("text/plain", std::nullopt),
    });
    expect(removed.ok, "mimeapps remove edit succeeds");
    text = readFile(configHome / "mimeapps.list");
    expect(text.find("text/plain=new.desktop") == std::string::npos, "mimeapps remove drops default");
    expect(text.find("# keep this comment") != std::string::npos, "mimeapps remove keeps comments");
  }

  void testDefaultApps(const std::filesystem::path& root) {
    const std::filesystem::path configHome = root / "default-apps-config";
    setEnv("XDG_CONFIG_HOME", configHome);
    setEnv("XDG_CONFIG_DIRS", root / "default-apps-etc");
    setEnv("XDG_DATA_HOME", root / "default-apps-data");
    setEnv("XDG_DATA_DIRS", root / "default-apps-system");
    unsetEnv("XDG_CURRENT_DESKTOP");

    const std::filesystem::path appsDir = root / "default-apps-entries";
    writeFile(
        appsDir / "foo.desktop",
        "[Desktop Entry]\nType=Application\nName=Foo\nMimeType=x-scheme-handler/https;text/html;\n"
    );
    writeFile(
        appsDir / "bar.desktop",
        "[Desktop Entry]\nType=Application\nName=Bar\nMimeType=x-scheme-handler/https;x-scheme-handler/http;\n"
    );
    writeFile(
        appsDir / "hidden.desktop",
        "[Desktop Entry]\nType=Application\nName=Hidden\nNoDisplay=true\nMimeType=x-scheme-handler/https;\n"
    );
    writeFile(
        appsDir / "mail.desktop",
        "[Desktop Entry]\nType=Application\nName=Mail\nMimeType=x-scheme-handler/mailto;\n"
    );
    const desktop_entry::Catalog catalog = desktop_entry::discover({appsDir});

    writeFile(configHome / "mimeapps.list", "[Default Applications]\nx-scheme-handler/https=foo.desktop\n");
    const default_apps::Draft loaded = default_apps::load();
    expect(!loaded.dirty(), "loaded default app draft is clean");
    expect(
        loaded.choices.at("browser").value_or("") == "foo.desktop", "loaded draft reads explicit default"
    );
    expect(!loaded.choices.at("mail").has_value(), "categories without explicit defaults are automatic");

    default_apps::Draft draft = loaded;
    draft.choose("browser", std::string("bar.desktop"));
    expect(draft.dirty(), "choosing a default app is dirty");
    expect(default_apps::changedCategoryCount(draft) == 1, "changed category count");
    draft.discard();
    expect(!draft.dirty() && draft.choices.at("browser").value_or("") == "foo.desktop", "default app discard restores loaded");

    draft.choose("browser", std::string("bar.desktop"));
    draft.markApplied();
    expect(!draft.dirty() && draft.loadedChoices.at("browser").value_or("") == "bar.desktop", "default app markApplied");
    draft.reset();
    expect(draft.dirty() && draft.resetRequested, "default app reset is dirty");
    expect(!draft.choices.at("browser").has_value(), "default app reset stages automatic");

    const std::vector<std::string> associations = {
        "bar.desktop",
        "hidden.desktop",
        "foo.desktop",
        "missing.desktop",
    };
    const default_apps::Category& browser = default_apps::categories().front();
    const std::vector<std::string> candidates = default_apps::candidates(browser, catalog, associations);
    expect(!candidates.empty() && candidates.front() == "foo.desktop", "candidate explicit default is first");
    expect(std::ranges::find(candidates, "bar.desktop") != candidates.end(), "candidate associations included");
    expect(std::ranges::find(candidates, "hidden.desktop") != candidates.end(), "NoDisplay candidate included");
    expect(std::ranges::find(candidates, "missing.desktop") == candidates.end(), "missing candidate excluded");
    expect(default_apps::effectiveChoice(browser, catalog).value_or("") == "foo.desktop", "effective choice uses explicit default");
    const default_apps::Category& mail = default_apps::categories()[1];
    expect(default_apps::effectiveChoice(mail, catalog).value_or("") == "mail.desktop", "effective choice falls back to MIME");

    default_apps::Draft unsupported;
    unsupported.loadedChoices["browser"] = std::nullopt;
    unsupported.choose("browser", std::string("foo.desktop"));
    const std::vector<settings::FileEdit> supported = default_apps::fileEdits(unsupported, catalog);
    const auto hasEdit = [&supported](std::string_view mime) {
      return std::ranges::any_of(supported, [mime](const settings::FileEdit& edit) { return edit.key == mime; });
    };
    expect(hasEdit("x-scheme-handler/https"), "default app writes primary MIME");
    expect(hasEdit("text/html"), "default app writes supported secondary MIME");
    expect(!hasEdit("x-scheme-handler/http"), "default app skips unsupported secondary MIME");
    expect(!hasEdit("application/xhtml+xml"), "default app skips unsupported xhtml MIME");

    default_apps::Draft automatic = loaded;
    automatic.choose("browser", std::nullopt);
    const std::vector<settings::FileEdit> automaticEdits = default_apps::fileEdits(automatic, catalog);
    expect(automaticEdits.size() == browser.mimeTypes.size(), "automatic removes every browser MIME");
    for (const settings::FileEdit& edit : automaticEdits) {
      expect(!edit.value.has_value(), "automatic removal has no value");
    }

    default_apps::Draft reset;
    reset.reset();
    std::size_t totalMimeKeys = 0;
    for (const default_apps::Category& category : default_apps::categories()) {
      totalMimeKeys += category.mimeTypes.size();
    }
    const std::vector<settings::FileEdit> resetEdits = default_apps::fileEdits(reset, catalog);
    expect(resetEdits.size() == totalMimeKeys, "reset removes all category MIME keys");
    for (const settings::FileEdit& edit : resetEdits) {
      expect(!edit.value.has_value(), "reset removal has no value");
    }

    default_apps::Draft invalid = loaded;
    invalid.choose("browser", std::string("missing.desktop"));
    expect(default_apps::validate(invalid, catalog).has_value(), "missing selected app is rejected");

    default_apps::Draft unchangedMissing;
    unchangedMissing.loadedChoices["browser"] = "missing.desktop";
    unchangedMissing.choices["browser"] = "missing.desktop";
    unchangedMissing.loadedChoices["mail"] = std::nullopt;
    unchangedMissing.choices["mail"] = "foo.desktop";
    expect(
        !default_apps::validate(unchangedMissing, catalog).has_value(),
        "unchanged missing default does not block an unrelated category change"
    );
    unchangedMissing.loadedChoices["browser"] = std::nullopt;
    expect(
        default_apps::validate(unchangedMissing, catalog).has_value(),
        "changed missing default is rejected"
    );

    default_apps::Draft resetWithMissing;
    resetWithMissing.resetRequested = true;
    resetWithMissing.choices["browser"] = "missing.desktop";
    expect(
        !default_apps::validate(resetWithMissing, catalog).has_value(),
        "reset does not validate ignored choices"
    );
  }

  void testGSettingsUnavailable() {
    expect(!gsettings::available("dev.umbriel.nonexistent", "missing"), "unavailable schema is reported");
    const gsettings::StringResult read = gsettings::readString("dev.umbriel.nonexistent", "missing");
    expect(!read.ok && !read.error.empty(), "unavailable GSettings read returns an error");
    const gsettings::Result applied = gsettings::applyString("dev.umbriel.nonexistent", "missing", std::string("x"));
    expect(!applied.ok && !applied.error.empty(), "unavailable GSettings write returns an error");

    if (gsettings::available("org.gnome.desktop.interface", "icon-theme")) {
      const gsettings::StringResult theme = gsettings::readString("org.gnome.desktop.interface", "icon-theme");
      expect(theme.ok, "available GSettings icon-theme reads");
      std::cout << "GSettings icon-theme: " << theme.value << '\n';
    } else {
      std::cout << "SKIP: GSettings org.gnome.desktop.interface icon-theme is unavailable\n";
    }
  }

} // namespace

int main() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("umbriel-settings-desktop-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);

  setEnv("XDG_STATE_HOME", root / "state");
  setEnv("HOME", root / "home");
  setEnv("XDG_DATA_HOME", root / "data");
  setEnv("XDG_CONFIG_HOME", root / "config");
  setEnv("XDG_DATA_DIRS", root / "system1");
  setEnv("XDG_CONFIG_DIRS", root / "etc1");
  unsetEnv("XCURSOR_PATH");
  unsetEnv("XDG_CURRENT_DESKTOP");
  unsetEnv("QT_QPA_PLATFORMTHEME");

  testIni();
  testXdg(root);
  testIconDiscovery(root);
  testExternalEdits(root);
  testIconEdits(root);
  testCursorThemes(root);
  testXcursorLoad(root);
  testCursorEffective(root);
  testCursorEdits(root);
  testCursorStore(root);
  testDesktopEntry(root);
  testMimeApps(root);
  testDefaultApps(root);
  testCombinedExternalEdits(root);
  testGSettingsUnavailable();

  std::filesystem::remove_all(root);
  if (g_failures != 0) {
    std::cerr << g_failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all desktop tests passed\n";
  return 0;
}
