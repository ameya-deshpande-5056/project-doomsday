package com.doomsday.app

import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File

class StreamingCancellationTest {
    @Test
    fun streamingReturnsPartialTextAfterCancel() {
        val context = InstrumentationRegistry.getInstrumentation().context
        DoomsdayBridge.nativeInitDataDir(File(context.filesDir, "stream-cancel-test").absolutePath)

        assumeTrue("model.gguf asset not bundled; skipping", "model.gguf" in context.assets.list("")!!)
        val modelFile = File(context.filesDir, "models/model.gguf")
        modelFile.parentFile?.mkdirs()
        if (!modelFile.exists()) {
            context.assets.open("model.gguf").use { input ->
                modelFile.outputStream().use { output -> input.copyTo(output) }
            }
        }
        val loadError = DoomsdayBridge.nativeLoadModel(modelFile.absolutePath, 512, 4)
        assertTrue("model load failed: $loadError", loadError.isEmpty())

        val tokens = mutableListOf<String>()
        var result: String? = null
        val worker = Thread {
            result = DoomsdayBridge.nativeGenerateStreaming(
                "Tell a long story about a robot learning to paint.",
                64,
                0.7f,
                object : TokenCallback {
                    override fun onToken(piece: String) {
                        synchronized(tokens) { tokens.add(piece) }
                    }
                }
            )
        }
        worker.start()
        Thread.sleep(100)
        DoomsdayBridge.nativeCancelGeneration()
        worker.join(10000)

        assertTrue("generation did not finish: $result", result != null)
        assertTrue("generation errored: $result", !result!!.startsWith("ERROR"))
        assertTrue("no streamed tokens were delivered", tokens.isNotEmpty())
    }
}