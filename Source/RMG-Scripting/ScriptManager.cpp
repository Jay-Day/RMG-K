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

#include <iostream>

ScriptManager& ScriptManager::GetInstance() {
    static ScriptManager instance;
    return instance;
}

uint64_t ScriptManager::NewInstanceId() {
    return m_nextInstanceId.fetch_add(1);
}

bool ScriptManager::LoadScript(const std::string& filepath, uint64_t instanceId) {
    if (instanceId == 0)
        instanceId = NewInstanceId();

    // Built and evaluated without m_mutex: the script's top level can take a
    // while, and emulation keeps running the other scripts meanwhile.
    auto engine = std::make_shared<ScriptEngine>();
    if (!engine->Initialize()) {
        std::cerr << "ScriptManager: failed to initialize engine for " << filepath << std::endl;
        return false;
    }

    engine->SetOutputCallback(MakeOutputCallback(instanceId));
    engine->SetInputPromptCallback(MakePromptCallback(instanceId));

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_loading[instanceId] = engine;
    }
    const bool loaded = engine->LoadScript(filepath);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_loading.erase(instanceId);
    }

    // not running: it was stopped while its top level ran
    if (!loaded || !engine->IsRunning()) {
        engine->Shutdown();
        return false;
    }

    // If the script registered no persistent callbacks it has fully run — clean up immediately.
    if (!engine->HasCallbacks()) {
        engine->Shutdown();
        if (m_endCallback)
            m_endCallback(instanceId, ScriptEnd::Done);
        return true;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_engines[instanceId] = Instance{filepath, engine};
    UpdateSnapshot();
    return true;
}

bool ScriptManager::StopInstance(uint64_t instanceId) {
    std::shared_ptr<ScriptEngine> engine;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_engines.find(instanceId);
        if (it != m_engines.end()) {
            engine = std::move(it->second.engine);
            m_engines.erase(it);
            UpdateSnapshot();
        } else {
            auto loading = m_loading.find(instanceId);
            if (loading == m_loading.end()) return false;
            engine = loading->second;
        }
    }
    engine->Shutdown();
    return true;
}

bool ScriptManager::StopScript(const std::string& filepath) {
    std::vector<std::shared_ptr<ScriptEngine>> engines;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_engines.begin(); it != m_engines.end();) {
            if (it->second.filepath == filepath) {
                engines.push_back(std::move(it->second.engine));
                it = m_engines.erase(it);
            } else {
                ++it;
            }
        }
        UpdateSnapshot();
    }
    for (auto& engine : engines)
        engine->Shutdown();
    return !engines.empty();
}

void ScriptManager::StopAll() {
    std::unordered_map<uint64_t, Instance> engines;
    std::vector<std::shared_ptr<ScriptEngine>> loading;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        engines.swap(m_engines);
        UpdateSnapshot();
        for (const auto& [id, engine] : m_loading)
            loading.push_back(engine);
    }
    for (auto& engine : loading)
        engine->Shutdown();
    for (auto& [id, inst] : engines)
        inst.engine->Shutdown();
}

std::vector<std::string> ScriptManager::GetRunningScripts() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> result;
    result.reserve(m_engines.size());
    for (const auto& [id, inst] : m_engines)
        result.push_back(inst.filepath);
    return result;
}

bool ScriptManager::IsScriptRunning(const std::string& filepath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& [id, inst] : m_engines)
        if (inst.filepath == filepath)
            return true;
    return false;
}

bool ScriptManager::IsInstanceRunning(uint64_t instanceId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_engines.count(instanceId) > 0;
}

std::string ScriptManager::GetInstanceFilepath(uint64_t instanceId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_engines.find(instanceId);
    return it == m_engines.end() ? std::string() : it->second.filepath;
}

void ScriptManager::SetOutputCallback(std::function<void(uint64_t, const std::string&)> callback) {
    m_outputCallback = std::move(callback);
    // Update all already-running engines.
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [id, inst] : m_engines)
        inst.engine->SetOutputCallback(MakeOutputCallback(id));
}

void ScriptManager::UpdateSnapshot() {
    auto list = std::make_shared<EngineList>();
    for (const auto& [id, inst] : m_engines)
        list->push_back(inst.engine);
    m_hasEngines = !list->empty();
    m_snapshot = std::move(list);
}

std::shared_ptr<const ScriptManager::EngineList> ScriptManager::Snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void ScriptManager::OnFrameUpdate(uint32_t pc) {
    if (!m_hasEngines) return;
    const auto engines = Snapshot();
    for (const auto& engine : *engines) {
        engine->FireFrameCallbacks();
        if (pc != 0)
            engine->FireBreakpointCallback(pc);
    }
}

void ScriptManager::OnPCUpdate(uint32_t pc) {
    // called for every instruction, so bail out early when nothing hooks one
    if (!m_hasEngines || !ScriptEngine::AnyBreakpoints()) return;
    const auto engines = Snapshot();
    for (const auto& engine : *engines)
        engine->FireBreakpointCallback(pc);
}

void ScriptManager::OnEmulationStop() {
    if (m_endCallback) {
        std::vector<uint64_t> running;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto& [id, inst] : m_engines)
                running.push_back(id);
            // StopAll stops these too, so their runs have to hear about it
            for (const auto& [id, engine] : m_loading)
                running.push_back(id);
        }
        for (uint64_t id : running)
            m_endCallback(id, ScriptEnd::Stopped);
    }
    StopAll();
}

void ScriptManager::SubmitInput(const std::string& text) {
    // Delivered without m_mutex: an on_input handler can wait in emu.input()
    // for the next line typed.
    const auto engines = Snapshot();
    if (!engines) return;
    for (const auto& engine : *engines)
        engine->FireInputCallback(text);
}

bool ScriptManager::SubmitInputTo(uint64_t instanceId, const std::string& text) {
    std::shared_ptr<ScriptEngine> engine;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_engines.find(instanceId);
        if (it == m_engines.end()) return false;
        engine = it->second.engine;
    }
    return engine->FireInputCallback(text);
}

void ScriptManager::SetEndCallback(std::function<void(uint64_t, ScriptEnd)> callback) {
    m_endCallback = std::move(callback);
}

void ScriptManager::SetInputPromptCallback(std::function<std::string(uint64_t, const std::string&)> callback) {
    m_inputPromptCallback = std::move(callback);
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& [id, inst] : m_engines)
        inst.engine->SetInputPromptCallback(MakePromptCallback(id));
}

void ScriptManager::SetInputStateCallback(std::function<void(uint64_t, bool)> callback) {
    m_inputStateCallback = std::move(callback);
}

std::function<void(const std::string&)> ScriptManager::MakeOutputCallback(uint64_t id) {
    auto cb = m_outputCallback;
    return [id, cb](const std::string& line) {
        if (cb) cb(id, line);
    };
}

std::function<std::string(const std::string&)> ScriptManager::MakePromptCallback(uint64_t id) {
    if (!m_inputPromptCallback)
        return nullptr;
    auto prompt = m_inputPromptCallback;
    return [this, prompt, id](const std::string& message) -> std::string {
        if (m_inputStateCallback) m_inputStateCallback(id, true);
        std::string result = prompt(id, message);
        if (m_inputStateCallback) m_inputStateCallback(id, false);
        return result;
    };
}

void ScriptManager::OnEmulationPause() {
}

void ScriptManager::OnEmulationResume() {
}
