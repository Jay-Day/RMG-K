/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "ScriptManager.hpp"
#include "ScriptEngine.hpp"

#include <filesystem>
#include <iostream>

ScriptManager& ScriptManager::GetInstance() {
    static ScriptManager instance;
    return instance;
}

std::shared_ptr<const ScriptManager::EngineList> ScriptManager::Snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void ScriptManager::RebuildSnapshot() {
    auto list = std::make_shared<EngineList>();
    list->reserve(m_engines.size());
    for (const auto& [fp, engine] : m_engines)
        list->push_back(engine);
    m_snapshot = std::move(list);
}

bool ScriptManager::LoadScript(const std::string& filepath) {
    if (IsScriptRunning(filepath)) {
        if (m_outputCallback)
            m_outputCallback("[already running] " + filepath);
        return false;
    }

    // Built and evaluated without m_mutex: the script's top level can take a
    // while, and emulation keeps running the other scripts meanwhile.
    auto engine = std::make_shared<ScriptEngine>();
    if (!engine->Initialize()) {
        std::cerr << "ScriptManager: failed to initialize engine for " << filepath << std::endl;
        return false;
    }

    // Capture the filepath so the output prefix identifies the script.
    std::string fp = filepath;
    std::function<void(const std::string&)> cb = m_outputCallback;
    engine->SetOutputCallback([fp, cb](const std::string& line) {
        if (cb) cb(line);
    });
    engine->SetInputPromptCallback(m_inputPromptCallback);

    if (!engine->LoadScript(filepath)) {
        engine->Shutdown();
        return false;
    }

    // If the script registered no persistent callbacks it has fully run — clean up immediately.
    if (!engine->HasCallbacks()) {
        engine->Shutdown();
        if (m_outputCallback) {
            std::string name = std::filesystem::path(filepath).filename().string();
            m_outputCallback("[done] " + name);
        }
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_engines.count(filepath) == 0) {
            m_engines[filepath] = engine;
            RebuildSnapshot();
            return true;
        }
    }

    // Loaded twice at once: keep the first.
    engine->Shutdown();
    return false;
}

bool ScriptManager::StopScript(const std::string& filepath) {
    std::shared_ptr<ScriptEngine> engine;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_engines.find(filepath);
        if (it == m_engines.end()) return false;
        engine = std::move(it->second);
        m_engines.erase(it);
        RebuildSnapshot();
    }
    // Waits for a callback the emulation thread is still running in it.
    engine->Shutdown();
    return true;
}

void ScriptManager::StopAll() {
    std::unordered_map<std::string, std::shared_ptr<ScriptEngine>> engines;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        engines.swap(m_engines);
        RebuildSnapshot();
    }
    for (auto& [fp, engine] : engines)
        engine->Shutdown();
}

std::vector<std::string> ScriptManager::GetRunningScripts() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> result;
    result.reserve(m_engines.size());
    for (const auto& [fp, _] : m_engines)
        result.push_back(fp);
    return result;
}

bool ScriptManager::IsScriptRunning(const std::string& filepath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_engines.count(filepath) > 0;
}

void ScriptManager::SetOutputCallback(std::function<void(const std::string&)> callback) {
    m_outputCallback = std::move(callback);
    // Update all already-running engines.
    std::function<void(const std::string&)> cb = m_outputCallback;
    for (const auto& engine : *Snapshot()) {
        engine->SetOutputCallback(cb);
    }
}

void ScriptManager::OnFrameUpdate(uint32_t pc) {
    for (const auto& engine : *Snapshot()) {
        engine->FireFrameCallbacks();
        if (pc != 0)
            engine->FireBreakpointCallback(pc);
    }
}

void ScriptManager::OnPCUpdate(uint32_t pc) {
    for (const auto& engine : *Snapshot()) {
        engine->FireBreakpointCallback(pc);
    }
}

void ScriptManager::OnEmulationStop() {
    if (m_outputCallback) {
        for (const std::string& fp : GetRunningScripts()) {
            std::string name = std::filesystem::path(fp).filename().string();
            m_outputCallback("[stopped] " + name);
        }
    }
    StopAll();
}

void ScriptManager::SubmitInput(const std::string& text) {
    for (const auto& engine : *Snapshot())
        engine->FireInputCallback(text);
}

void ScriptManager::SetInputPromptCallback(std::function<std::string(const std::string&)> callback) {
    m_inputPromptCallback = std::move(callback);
    for (const auto& engine : *Snapshot())
        engine->SetInputPromptCallback(m_inputPromptCallback);
}

void ScriptManager::OnEmulationPause() {
}

void ScriptManager::OnEmulationResume() {
}
