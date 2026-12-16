// PROJECT DOOMSDAY - native inference engine built on a pinned llama.cpp snapshot.
#pragma once

#include "conversation.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dd {

class LlamaEngine;

struct LoadOptions {
    uint32_t n_ctx = 4096;
    int threads = 0;      // 0 = auto
    int gpu_layers = 0;   // 0 = CPU only, negative = all layers
};

struct GenParams {
    int max_tokens = 0;  // 0 = generate until model finishes / context exhausted
    double temperature = 0.7;
    int top_k = 40;
    double top_p = 0.95;
    double min_p = 0.05;
    double repeat_penalty = 1.1;
    int repeat_last_n = 64;
    uint32_t seed = 0xFFFFFFFFu;
};

struct GenerateOutput {
    bool ok = false;
    bool cancelled = false;
    bool context_exhausted = false;
    std::string text;
    std::string error;
    int prompt_tokens = 0;
    int generated_tokens = 0;
    double seconds = 0.0;
    double tokens_per_second = 0.0;
    bool used_chat_template = false;
};

// Formats chat messages into a prompt. Uses the GGUF template through llama.cpp's
// template engine; falls back to ChatML when the template is not supported.
std::string format_chat_prompt(const std::string& tmpl, const std::vector<ChatMessage>& messages, bool& used_template);

// Build a prompt and apply a context-exhaustion strategy without changing stored
// history. Returns true when a prompt fits; reports the action taken.
bool prepare_prompt_with_context_strategy(
    LlamaEngine& engine,
    const std::string& tmpl,
    bool use_chat_template,
    const std::string& system_prompt,
    const std::vector<ChatMessage>& history,
    const std::string& user_text,
    const std::string& strategy_in,
    bool& used_template,
    std::string& full_prompt,
    std::string& report,
    bool& started_new_conversation,
    std::string& error);

class LlamaEngine {
public:
    LlamaEngine();
    ~LlamaEngine();
    LlamaEngine(const LlamaEngine&) = delete;
    LlamaEngine& operator=(const LlamaEngine&) = delete;

    bool load(const std::string& model_path, const LoadOptions& opts, std::string* err = nullptr);
    void unload();
    bool is_loaded() const;
    const std::string& model_path() const;
    uint32_t n_ctx() const;
    uint32_t train_ctx() const;
    std::string chat_template() const; // model's default template, if any
    // Count prompt tokens with the loaded model, without generating.
    int count_tokens(const std::string& text) const;

    // Generate from an already-formatted prompt. Streams text pieces through on_piece.
    // Set cancel to true from another thread to stop generation.
    GenerateOutput generate(const std::string& prompt, const GenParams& params,
                            const std::function<void(const std::string&)>& on_piece = {},
                            const std::atomic<bool>* cancel = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string llama_runtime_version();

} // namespace dd
