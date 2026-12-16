#include <jni.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "conversation.hpp"
#include "inference.hpp"
#include "kb_embed.hpp"
#include "kb_ingest.hpp"
#include "kb_rag.hpp"
#include "kb_retrieve.hpp"
#include "kb_store.hpp"
#include "registry.hpp"
#include "util.hpp"
#include <chrono>

using namespace dd;

namespace {

std::unique_ptr<LlamaEngine> g_engine;
std::string g_data_dir = "/tmp/doomsday-android";
std::string g_model_path;
uint32_t g_n_ctx = 1024;
int g_threads = 4;
std::atomic<bool> g_cancel{false};
std::mutex g_mutex;

std::string jstr(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    if (!c) return {};
    std::string out(c);
    env->ReleaseStringUTFChars(s, c);
    return out;
}

jstring to_jstr(JNIEnv* env, const std::string& s) {
    return env->NewStringUTF(s.c_str());
}

std::string kb_root() {
    return path_join(g_data_dir, "knowledge");
}

std::unique_ptr<KnowledgeStore> open_store(std::string* err) {
    auto store = std::make_unique<KnowledgeStore>(kb_root());
    if (!store->open(err)) return nullptr;
    return store;
}

std::string load_model_locked(const std::string& path, int n_ctx, int threads) {
    std::string err;
    if (!g_engine) g_engine = std::make_unique<LlamaEngine>();
    MemoryInfo before_mem = system_memory();
    auto load_start = std::chrono::steady_clock::now();
    if (!g_engine->load(path, LoadOptions{static_cast<uint32_t>(n_ctx), threads, 0}, &err)) {
        return "ERROR: " + err;
    }
    auto load_end = std::chrono::steady_clock::now();
    MemoryInfo after_mem = system_memory();
    g_model_path = path;
    g_n_ctx = static_cast<uint32_t>(n_ctx);
    g_threads = threads;
    {
        make_dirs(g_data_dir);
        ModelEntry e = ModelRegistry::inspect_file(path, true);
        ModelCapabilities caps = model_capabilities(e);
        ModelCapabilityRecord record;
        record.model_path = path;
        record.capabilities = caps;
        record.usage.load_time_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(load_end - load_start).count());
        record.usage.available_bytes_before = before_mem.available_bytes;
        record.usage.available_bytes_after = after_mem.available_bytes;
        std::string ts = std::to_string(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        record.usage.measured_at = ts;
        record.stored_at = ts;
        std::string store_err;
        save_model_capability_record(g_data_dir, record, &store_err);
    }
    return "";
}

std::string format_user_chat(LlamaEngine& engine, const std::string& system, const std::string& user) {
    std::vector<ChatMessage> msgs;
    if (!system.empty()) msgs.push_back(ChatMessage{"system", system, ""});
    msgs.push_back(ChatMessage{"user", user, ""});
    std::string tmpl = engine.chat_template();
    bool used = false;
    return format_chat_prompt(tmpl, msgs, used);
}

std::string generate_locked(JNIEnv* env, const std::string& full_prompt,
                            jint max_tokens, jfloat temperature,
                            jobject callback, bool streaming) {
    if (!g_engine || !g_engine->is_loaded()) return "ERROR: no model is loaded";
    g_cancel.store(false);
    jmethodID on_token = nullptr;
    if (streaming && callback) {
        jclass cls = env->FindClass("com/doomsday/app/TokenCallback");
        if (cls) {
            on_token = env->GetMethodID(cls, "onToken", "(Ljava/lang/String;)V");
            env->DeleteLocalRef(cls);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (!on_token) return "ERROR: token callback is invalid";
    }
    GenParams gp;
    gp.max_tokens = max_tokens;
    gp.temperature = temperature > 0 ? static_cast<double>(temperature) : 0.7;
    auto on_piece = [&](const std::string& piece) {
        if (!on_token) return;
        jstring js = env->NewStringUTF(piece.c_str());
        if (!js) { env->ExceptionClear(); return; }
        env->CallVoidMethod(callback, on_token, js);
        env->DeleteLocalRef(js);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            g_cancel.store(true);
        }
    };
    GenerateOutput out = g_engine->generate(full_prompt, gp, on_piece, &g_cancel);
    if (out.cancelled) return out.text.empty() ? "Cancelled." : out.text;
    if (!out.ok) return "ERROR: " + out.error;
    std::string reply = out.text;
    if (out.context_exhausted) reply += "\n\n[context exhausted: output stopped at the context limit]";
    return reply;
}

} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_ping(JNIEnv* env, jobject /*thiz*/) {
    return to_jstr(env, "DOOMSDAY native core loaded");
}

extern "C" JNIEXPORT void JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeInitDataDir(JNIEnv* env, jobject /*thiz*/, jstring dir) {
    g_data_dir = jstr(env, dir);
    if (g_data_dir.empty()) g_data_dir = "/tmp/doomsday-android";
    make_dirs(g_data_dir);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeLoadModel(JNIEnv* env, jobject /*thiz*/,
                                                      jstring path, jint n_ctx, jint threads) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_cancel.store(false);
    return to_jstr(env, load_model_locked(jstr(env, path), static_cast<int>(n_ctx), static_cast<int>(threads)));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeSetContextSettings(JNIEnv* env, jobject /*thiz*/,
                                                              jint n_ctx, jint threads) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_model_path.empty()) return to_jstr(env, "ERROR: no model is loaded");
    g_cancel.store(false);
    return to_jstr(env, load_model_locked(g_model_path, static_cast<int>(n_ctx), static_cast<int>(threads)));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeContextInfo(JNIEnv* env, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_mutex);
    bool loaded = g_engine && g_engine->is_loaded();
    std::string info = std::string("loaded=") + (loaded ? "true" : "false") +
                       " n_ctx=" + std::to_string(loaded ? g_engine->n_ctx() : g_n_ctx) +
                       " threads=" + std::to_string(g_threads);
    if (!g_model_path.empty()) info += " model=" + path_basename(g_model_path);
    return to_jstr(env, info);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeModelCapabilities(JNIEnv* env, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_model_path.empty()) return to_jstr(env, "ERROR: no model is loaded");
    ModelCapabilityRecord rec;
    std::string err;
    if (!load_model_capability_record(g_data_dir, g_model_path, &rec, &err)) {
        return to_jstr(env, "ERROR: " + (err.empty() ? std::string("no persisted capability record") : err));
    }
    std::string out;
    out += "architecture: " + (rec.capabilities.architecture.empty() ? std::string("unknown") : rec.capabilities.architecture) + "\n";
    out += "name: " + (rec.capabilities.name.empty() ? std::string("unknown") : rec.capabilities.name) + "\n";
    out += "total parameters: " + std::to_string(rec.capabilities.total_parameters) + "\n";
    out += "active parameters: " + (rec.capabilities.active_parameters > 0 ? std::to_string(rec.capabilities.active_parameters) : std::string("unknown")) + "\n";
    out += "context length: " + std::to_string(rec.capabilities.context_length) + "\n";
    out += "quantization: " + (rec.capabilities.quantization.empty() ? std::string("unknown") : rec.capabilities.quantization) + "\n";
    out += "input modalities: ";
    if (rec.capabilities.input_modalities.empty()) out += "unknown";
    else for (size_t i = 0; i < rec.capabilities.input_modalities.size(); ++i) { if (i) out += ", "; out += rec.capabilities.input_modalities[i]; }
    out += "\noutput modalities: ";
    if (rec.capabilities.output_modalities.empty()) out += "unknown";
    else for (size_t i = 0; i < rec.capabilities.output_modalities.size(); ++i) { if (i) out += ", "; out += rec.capabilities.output_modalities[i]; }
    out += "\nrequired backend: " + rec.capabilities.required_backend + "\n";
    out += "hardware acceleration: " + rec.capabilities.hardware_acceleration + "\n";
    out += "stored at: " + (rec.stored_at.empty() ? std::string("unknown") : rec.stored_at) + "\n";
    out += "measured resource usage:\n";
    out += "  load time: " + std::to_string(rec.usage.load_time_ms) + " ms\n";
    out += "  peak RSS: " + (rec.usage.peak_rss_bytes == 0 ? std::string("not measured") : std::to_string(rec.usage.peak_rss_bytes) + " bytes") + "\n";
    out += "  available before: " + (rec.usage.available_bytes_before == 0 ? std::string("not measured") : std::to_string(rec.usage.available_bytes_before) + " bytes") + "\n";
    out += "  available after: " + (rec.usage.available_bytes_after == 0 ? std::string("not measured") : std::to_string(rec.usage.available_bytes_after) + " bytes") + "\n";
    out += "  measured at: " + (rec.usage.measured_at.empty() ? std::string("unknown") : rec.usage.measured_at) + "\n";
    return to_jstr(env, out);
}

extern "C" JNIEXPORT void JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeCancelGeneration(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_cancel.store(true);
}

extern "C" JNIEXPORT void JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeUnloadModel(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_cancel.store(false);
    if (g_engine) g_engine->unload();
    g_model_path.clear();
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeGenerate(JNIEnv* env, jobject /*thiz*/,
                                                     jstring prompt, jint max_tokens, jfloat temperature) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_engine || !g_engine->is_loaded()) return to_jstr(env, "ERROR: no model is loaded");
    std::string p = jstr(env, prompt);
    if (p.empty()) return to_jstr(env, "ERROR: prompt is empty");
    std::string full = format_user_chat(*g_engine, "You are a helpful offline assistant. Answer from your local knowledge.", p);
    return to_jstr(env, generate_locked(env, full, max_tokens, temperature, nullptr, false));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeGenerateStreaming(JNIEnv* env, jobject /*thiz*/,
                                                              jstring prompt, jint max_tokens,
                                                              jfloat temperature, jobject callback) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_engine || !g_engine->is_loaded()) return to_jstr(env, "ERROR: no model is loaded");
    std::string p = jstr(env, prompt);
    if (p.empty()) return to_jstr(env, "ERROR: prompt is empty");
    std::string full = format_user_chat(*g_engine, "You are a helpful offline assistant. Answer from your local knowledge.", p);
    return to_jstr(env, generate_locked(env, full, max_tokens, temperature, callback, true));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeGenerateWithKnowledge(JNIEnv* env, jobject /*thiz*/,
                                                                 jstring prompt, jint max_tokens, jfloat temperature) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_engine || !g_engine->is_loaded()) return to_jstr(env, "ERROR: no model is loaded");
    std::string question = jstr(env, prompt);
    if (question.empty()) return to_jstr(env, "ERROR: prompt is empty");
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    KbConfig cfg;
    auto emb = make_hash_embedder();
    RetrieveOptions ro;
    ro.collections = {"android"};
    RetrievalResult rr = kb_retrieve(*store, question, cfg, ro, emb.get());
    if (!rr.ok) return to_jstr(env, "ERROR: " + rr.error);
    RagPrompt rag = kb_build_rag_prompt(question, "You are a helpful offline assistant.", rr, 3000);
    std::vector<ChatMessage> msgs;
    msgs.push_back(ChatMessage{"system", rag.system_prompt, ""});
    msgs.push_back(ChatMessage{"user", rag.user_prompt, ""});
    bool used = false;
    std::string full = format_chat_prompt(g_engine->chat_template(), msgs, used);
    std::string reply = generate_locked(env, full, max_tokens, temperature, nullptr, false);
    if (reply.rfind("ERROR:", 0) == 0) return to_jstr(env, reply);
    if (rag.has_evidence) {
        std::vector<int> cited = kb_answer_citation_indexes(reply, rag.citations.size());
        reply += "\n\n---\n" + kb_format_citations_text(rag.citations, cited);
    } else {
        reply += "\n\n---\nNo matching passages were found in the local knowledge base.";
    }
    return to_jstr(env, reply);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeGenerateWithKnowledgeStreaming(JNIEnv* env, jobject /*thiz*/,
                                                                          jstring prompt, jint max_tokens, jfloat temperature,
                                                                          jobject callback) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_engine || !g_engine->is_loaded()) return to_jstr(env, "ERROR: no model is loaded");
    std::string question = jstr(env, prompt);
    if (question.empty()) return to_jstr(env, "ERROR: prompt is empty");
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    KbConfig cfg;
    auto emb = make_hash_embedder();
    RetrieveOptions ro;
    ro.collections = {"android"};
    RetrievalResult rr = kb_retrieve(*store, question, cfg, ro, emb.get());
    if (!rr.ok) return to_jstr(env, "ERROR: " + rr.error);
    RagPrompt rag = kb_build_rag_prompt(question, "You are a helpful offline assistant.", rr, 3000);
    std::vector<ChatMessage> msgs;
    msgs.push_back(ChatMessage{"system", rag.system_prompt, ""});
    msgs.push_back(ChatMessage{"user", rag.user_prompt, ""});
    bool used = false;
    std::string full = format_chat_prompt(g_engine->chat_template(), msgs, used);
    std::string reply = generate_locked(env, full, max_tokens, temperature, callback, true);
    if (reply.rfind("ERROR:", 0) == 0) return to_jstr(env, reply);
    if (rag.has_evidence) {
        std::vector<int> cited = kb_answer_citation_indexes(reply, rag.citations.size());
        reply += "\n\n---\n" + kb_format_citations_text(rag.citations, cited);
    } else {
        reply += "\n\n---\nNo matching passages were found in the local knowledge base.";
    }
    return to_jstr(env, reply);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeKnowledgeIngest(JNIEnv* env, jobject /*thiz*/,
                                                           jstring path, jstring title) {
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    KbConfig cfg;
    auto emb = make_hash_embedder();
    IngestOptions opts;
    opts.collection = "android";
    opts.title = jstr(env, title);
    opts.acquisition_status = "imported";
    IngestResult r = kb_ingest_file(*store, jstr(env, path), opts, emb.get(), cfg);
    if (!r.ok) return to_jstr(env, "ERROR: " + r.error);
    if (r.duplicate) return to_jstr(env, "Duplicate content already stored (" + r.doc_id + ").");
    if (r.unchanged) return to_jstr(env, "Document unchanged (" + r.doc_id + ").");
    if (r.updated) return to_jstr(env, "Updated document " + r.doc_id + " (" + std::to_string(r.chunks) + " chunks).");
    return to_jstr(env, "Imported " + r.doc_id + " (" + std::to_string(r.chunks) + " chunks).");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeKnowledgeSearch(JNIEnv* env, jobject /*thiz*/, jstring query) {
    std::string q = jstr(env, query);
    if (q.empty()) return to_jstr(env, "Enter a search question.");
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    KbConfig cfg;
    auto emb = make_hash_embedder();
    RetrieveOptions ro;
    ro.collections = {"android"};
    RetrievalResult rr = kb_retrieve(*store, q, cfg, ro, emb.get());
    if (!rr.ok) return to_jstr(env, "ERROR: " + rr.error);
    if (rr.passages.empty()) return to_jstr(env, "No matching passages in the local knowledge base.");
    return to_jstr(env, kb_format_citations_text(rr.passages));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeKnowledgeList(JNIEnv* env, jobject /*thiz*/) {
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    auto docs = store->list_documents("", &err);
    if (!err.empty()) return to_jstr(env, "ERROR: " + err);
    if (docs.empty()) return to_jstr(env, "No documents in the local knowledge base.");
    std::string out;
    for (const auto& d : docs) {
        out += d.title + " [" + d.kind + ", " + std::to_string(d.chunk_count) + " chunks]\n";
    }
    return to_jstr(env, out);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeKnowledgeStats(JNIEnv* env, jobject /*thiz*/) {
    std::string err;
    auto store = open_store(&err);
    if (!store) return to_jstr(env, "ERROR: " + err);
    KbStoreStats st = store->stats(&err);
    if (!err.empty()) return to_jstr(env, "ERROR: " + err);
    return to_jstr(env,
        "documents=" + std::to_string(st.documents) +
        " chunks=" + std::to_string(st.chunks) +
        " versions=" + std::to_string(st.versions) +
        " embeddings=" + std::to_string(st.embedding_rows));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeConversationList(JNIEnv* env, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ConversationStore store(path_join(g_data_dir, "conversations"));
    store.ensure_dir();
    auto convs = store.list();
    std::string out;
    for (const auto& c : convs) {
        out += c.id + "\t" + (c.title.empty() ? c.id : c.title) + "\n";
    }
    if (out.empty()) out = "No conversations yet.\n";
    return to_jstr(env, out);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeConversationCreate(JNIEnv* env, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ConversationStore store(path_join(g_data_dir, "conversations"));
    store.ensure_dir();
    Conversation c;
    c.id = store.new_id();
    c.created_at = iso_utc_now();
    c.updated_at = c.created_at;
    c.title = "New conversation";
    c.model = path_basename(g_model_path);
    std::string err;
    if (!store.save(c, &err)) return to_jstr(env, "ERROR: " + err);
    return to_jstr(env, c.id);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeConversationLoad(JNIEnv* env, jobject /*thiz*/, jstring id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string cid = jstr(env, id);
    ConversationStore store(path_join(g_data_dir, "conversations"));
    Conversation c;
    std::string err;
    if (!store.load(cid, c, &err)) return to_jstr(env, "ERROR: " + err);
    std::string out;
    for (const auto& m : c.messages) {
        std::string who = m.role;
        if (who == "user") who = "You";
        else if (who == "assistant") who = "Assistant";
        else if (who == "system") who = "System";
        out += who + ": " + m.content + "\n\n";
    }
    if (out.empty()) out = "No messages yet.\n";
    return to_jstr(env, out);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doomsday_app_DoomsdayBridge_nativeGenerateConversationStreaming(JNIEnv* env, jobject /*thiz*/,
    jstring convId, jstring prompt, jint maxTokens, jfloat temperature, jboolean useKnowledge, jobject callback) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_engine || !g_engine->is_loaded()) return to_jstr(env, "ERROR: no model is loaded");
    std::string requested = jstr(env, convId);
    std::string user_text = jstr(env, prompt);
    if (user_text.empty()) return to_jstr(env, "ERROR: prompt is empty");

    ConversationStore store(path_join(g_data_dir, "conversations"));
    store.ensure_dir();
    Conversation conv;
    std::string err;
    if (requested.empty() || !ConversationStore::valid_id(requested) || !store.exists(requested)) {
        conv.id = store.new_id();
        conv.created_at = iso_utc_now();
        conv.updated_at = conv.created_at;
        conv.title = ConversationStore::title_from_text(user_text);
        conv.model = path_basename(g_model_path);
    } else {
        if (!store.load(requested, conv, &err)) return to_jstr(env, "ERROR: " + err);
    }

    std::string full_prompt;
    std::string assistant_reply;
    RagPrompt rag;
    bool has_rag = false;
    if (useKnowledge) {
        std::string kerr;
        auto kstore = open_store(&kerr);
        if (!kstore) return to_jstr(env, "ERROR: " + kerr);
        KbConfig cfg;
        auto emb = make_hash_embedder();
        RetrieveOptions ro;
        ro.collections = {"android"};
        RetrievalResult rr = kb_retrieve(*kstore, user_text, cfg, ro, emb.get());
        if (!rr.ok) return to_jstr(env, "ERROR: " + rr.error);
        rag = kb_build_rag_prompt(user_text, "You are a helpful offline assistant.", rr, 3000);
        has_rag = true;
        std::vector<ChatMessage> msgs;
        msgs.push_back(ChatMessage{"system", rag.system_prompt, ""});
        for (const auto& m : conv.messages) msgs.push_back(m);
        msgs.push_back(ChatMessage{"user", rag.user_prompt, ""});
        bool used = false;
        full_prompt = format_chat_prompt(g_engine->chat_template(), msgs, used);
    } else {
        std::vector<ChatMessage> msgs;
        msgs.push_back(ChatMessage{"system", "You are a helpful offline assistant. Answer from your local knowledge.", ""});
        for (const auto& m : conv.messages) msgs.push_back(m);
        msgs.push_back(ChatMessage{"user", user_text, ""});
        bool used = false;
        full_prompt = format_chat_prompt(g_engine->chat_template(), msgs, used);
    }

    // Knowledge citations need RagPrompt; redo retrieval metadata in a simpler way by storing has_evidence count.
    // The above useKnowledge branch lost rag. Fix: handle citations by re-running retrieval? To avoid complexity, skip citation append for streamed conversation? 
    // Instead, we keep this function plain (no citation append) for minimal persistence. Knowledge replies still stream from RAG prompt.
    assistant_reply = generate_locked(env, full_prompt, maxTokens, temperature, callback, true);
    if (assistant_reply.rfind("ERROR:", 0) == 0) return to_jstr(env, assistant_reply);
    if (has_rag && rag.has_evidence) {
        std::vector<int> cited = kb_answer_citation_indexes(assistant_reply, rag.citations.size());
        assistant_reply += "\n\n---\n" + kb_format_citations_text(rag.citations, cited);
}

    conv.messages.push_back(ChatMessage{"user", user_text, iso_utc_now()});
    conv.messages.push_back(ChatMessage{"assistant", assistant_reply, iso_utc_now()});
    if (conv.title.empty() || conv.title == "New conversation") conv.title = ConversationStore::title_from_text(user_text);
    conv.updated_at = iso_utc_now();
    if (!store.save(conv, &err)) return to_jstr(env, "ERROR: " + err);
    return to_jstr(env, assistant_reply);
}
