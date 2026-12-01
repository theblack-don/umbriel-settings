#include "core/apply.h"

#include "core/command.h"
#include "core/file_io.h"
#include "core/include_manager.h"
#include "core/log.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

namespace {

  constexpr Logger kLog("apply");
  constexpr std::string_view kManagedFileName = "umbriel-settings.toml";

  std::string trim(std::string value) {
    const auto notSpace = [](unsigned char c) { return c != ' ' && c != '\t' && c != '\n' && c != '\r'; };
    const auto begin = std::find_if(value.begin(), value.end(), notSpace);
    const auto end = std::find_if(value.rbegin(), value.rend(), notSpace).base();
    if (begin >= end) {
      return {};
    }
    return std::string(begin, end);
  }

  std::string diagnosticsFromJson(const nlohmann::json& document) {
    std::string diagnostics;
    const auto it = document.find("diagnostics");
    if (it == document.end() || !it->is_array()) {
      return diagnostics;
    }
    for (const nlohmann::json& diagnostic : *it) {
      if (!diagnostic.is_object()) {
        continue;
      }
      const std::string severity = diagnostic.value("severity", "error");
      const std::string message = diagnostic.value("message", "");
      const std::string file = diagnostic.value("file", "");
      const int line = diagnostic.value("line", 0);
      if (!diagnostics.empty()) {
        diagnostics += '\n';
      }
      diagnostics += severity;
      if (!file.empty()) {
        diagnostics += " in " + file;
        if (line > 0) {
          diagnostics += ":" + std::to_string(line);
        }
      }
      diagnostics += ": " + message;
    }
    return diagnostics;
  }

  std::string validationFailure(const command::Result& result) {
    if (!result.out.empty()) {
      try {
        const nlohmann::json document = nlohmann::json::parse(result.out);
        const std::string diagnostics = diagnosticsFromJson(document);
        if (!diagnostics.empty()) {
          return diagnostics;
        }
      } catch (const nlohmann::json::exception&) {
      }
    }
    const std::string error = trim(result.err);
    if (!error.empty()) {
      return error;
    }
    const std::string output = trim(result.out);
    return output.empty() ? "the configuration did not validate" : output;
  }

  std::string replaceManagedInclude(std::string text, std::string_view replacement) {
    const std::string quoted = "\"" + std::string(kManagedFileName) + "\"";
    const std::string quotedReplacement = "\"" + std::string(replacement) + "\"";
    std::size_t position = 0;
    while ((position = text.find(quoted, position)) != std::string::npos) {
      text.replace(position, quoted.size(), quotedReplacement);
      position += quotedReplacement.size();
    }
    return text;
  }

  void cleanup(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }

} // namespace

namespace settings {

  ApplyResult validateManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content
  ) {
    ApplyResult result;

    std::string mainText;
    std::string error;
    if (!files::readText(configPath, mainText, &error)) {
      result.error = "Could not read the Umbriel config: " + error;
      return result;
    }

    const std::filesystem::path directory = managedPath.parent_path();
    const std::string tempName = "." + managedPath.filename().string() + ".candidate";
    const std::filesystem::path tempManaged = directory / tempName;
    const std::filesystem::path wrapper = directory / ".umbriel-settings.validate.toml";

    const auto removeTemporaryFiles = [&]() {
      cleanup(tempManaged);
      cleanup(wrapper);
    };

    if (!files::writeTextAtomic(tempManaged, content, &error)) {
      result.error = "Could not write the candidate settings: " + error;
      return result;
    }

    std::string wrapperText = replaceManagedInclude(mainText, tempName);
    bool wrapperChanged = false;
    if (!config_edit::ensureOptionalIncludeText(wrapperText, tempName, wrapperChanged, error)) {
      removeTemporaryFiles();
      result.error = "Could not prepare the validation config: " + error;
      return result;
    }

    if (!files::writeTextAtomic(wrapper, wrapperText, &error)) {
      removeTemporaryFiles();
      result.error = "Could not write the validation config: " + error;
      return result;
    }

    const command::Result validation =
        command::run({"umbriel", "config", "validate", "-c", wrapper.string(), "--json"}, std::chrono::seconds(15));
    if (!validation.ok()) {
      removeTemporaryFiles();
      result.error = "Umbriel rejected the configuration:\n" + validationFailure(validation);
      return result;
    }

    try {
      const nlohmann::json document = nlohmann::json::parse(validation.out);
      if (!document.value("valid", false)) {
        removeTemporaryFiles();
        const std::string diagnostics = diagnosticsFromJson(document);
        result.error = "Umbriel rejected the configuration:"
            + (diagnostics.empty() ? std::string(" no diagnostics were provided.") : "\n" + diagnostics);
        return result;
      }
    } catch (const nlohmann::json::exception& parseError) {
      removeTemporaryFiles();
      result.error = std::format("Could not parse Umbriel's validation response: {}", parseError.what());
      return result;
    }

    removeTemporaryFiles();
    result.ok = true;
    return result;
  }

  ApplyResult publishManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content,
      bool reloadConfig
  ) {
    ApplyResult result;

    // Validation passed. Keep the current files recoverable, then publish the
    // candidate and add the optional include to the real config.
    const auto configBackup = files::backupFile(configPath);
    if (!configBackup.empty()) {
      kLog.info("backed up config to {}", configBackup.string());
    }
    const auto managedBackup = files::backupFile(managedPath);
    if (!managedBackup.empty()) {
      kLog.info("backed up managed settings to {}", managedBackup.string());
    }

    std::string error;
    if (!files::writeTextAtomic(managedPath, content, &error)) {
      result.error = "Configuration validated, but the managed settings file could not be written: " + error;
      return result;
    }
    result.managedWritten = true;

    bool includeChanged = false;
    if (!config_edit::ensureOptionalInclude(configPath, kManagedFileName, includeChanged, error)) {
      result.error = "Settings were saved, but the optional include could not be added: " + error;
      return result;
    }
    result.includeChanged = includeChanged;

    if (reloadConfig) {
      const command::Result reload = command::run({"umbriel", "msg", "config-reload"}, std::chrono::seconds(10));
      if (!reload.ok()) {
        result.reloadFailed = true;
        result.error = "Settings were saved, but Umbriel could not reload: " + trim(reload.err);
        return result;
      }
    }

    result.ok = true;
    return result;
  }

  ApplyResult applyManagedSettings(
      const std::filesystem::path& configPath, const std::filesystem::path& managedPath, const std::string& content,
      bool reloadConfig
  ) {
    ApplyResult result = validateManagedSettings(configPath, managedPath, content);
    if (!result.ok) {
      return result;
    }
    return publishManagedSettings(configPath, managedPath, content, reloadConfig);
  }

} // namespace settings
