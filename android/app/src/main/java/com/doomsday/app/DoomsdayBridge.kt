package com.doomsday.app

interface TokenCallback {
    fun onToken(piece: String)
}

object DoomsdayBridge {
    init {
        System.loadLibrary("doomsday")
    }

    external fun ping(): String
    external fun nativeInitDataDir(dir: String)
    external fun nativeLoadModel(path: String, nCtx: Int, threads: Int): String
    external fun nativeSetContextSettings(nCtx: Int, threads: Int): String
    external fun nativeContextInfo(): String
    external fun nativeModelCapabilities(): String
    external fun nativeUnloadModel()
    external fun nativeCancelGeneration()
    external fun nativeGenerate(prompt: String, maxTokens: Int, temperature: Float): String
    external fun nativeGenerateStreaming(prompt: String, maxTokens: Int, temperature: Float, callback: TokenCallback): String
    external fun nativeGenerateWithKnowledge(prompt: String, maxTokens: Int, temperature: Float): String
    external fun nativeGenerateWithKnowledgeStreaming(prompt: String, maxTokens: Int, temperature: Float, callback: TokenCallback): String
    external fun nativeConversationList(): String
    external fun nativeConversationCreate(): String
    external fun nativeConversationLoad(id: String): String
    external fun nativeGenerateConversationStreaming(convId: String, prompt: String, maxTokens: Int, temperature: Float, useKnowledge: Boolean, callback: TokenCallback): String
    external fun nativeKnowledgeIngest(path: String, title: String): String
    external fun nativeKnowledgeSearch(query: String): String
    external fun nativeKnowledgeList(): String
    external fun nativeKnowledgeStats(): String
}
