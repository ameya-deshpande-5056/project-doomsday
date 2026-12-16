package com.doomsday.app

import android.content.Context
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.AndroidJUnit4
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

@RunWith(AndroidJUnit4::class)
class SmokeTest {
    @Test
    fun smokeTest() {
        val context = InstrumentationRegistry.getInstrumentation().context
        DoomsdayBridge.nativeInitDataDir(context.filesDir.absolutePath)

        // Model import: copy the bundled model into app storage (skip if not bundled).
        assumeTrue("model.gguf asset not bundled; skipping", "model.gguf" in context.assets.list("")!!)
        val modelFile = File(context.filesDir, "models/model.gguf")
        modelFile.parentFile?.mkdirs()
        context.assets.open("model.gguf").use { input ->
            modelFile.outputStream().use { output -> input.copyTo(output) }
        }
        assertTrue(modelFile.exists() && modelFile.length() > 0)

        val loadError = DoomsdayBridge.nativeLoadModel(modelFile.absolutePath, 512, 4)
        assertTrue("model load failed: $loadError", loadError.isEmpty())

        val answer = DoomsdayBridge.nativeGenerate("Hello", 8, 0.0f)
        assertTrue("generation failed: $answer", !answer.startsWith("ERROR") && answer.isNotBlank())

        // Knowledge import and search.
        val doc = File(context.filesDir, "knowledge_imports/notes.txt")
        doc.parentFile?.mkdirs()
        doc.writeText("Solar power is useful during grid failure. Water storage matters.")
        val ingest = DoomsdayBridge.nativeKnowledgeIngest(doc.absolutePath, doc.name)
        assertTrue("knowledge ingest failed: $ingest", !ingest.startsWith("ERROR"))
        val search = DoomsdayBridge.nativeKnowledgeSearch("water")
        assertTrue("knowledge search failed: $search", search.contains("Water") || search.contains("water"))
        val listed = DoomsdayBridge.nativeKnowledgeList()
        assertTrue("knowledge list failed: $listed", listed.contains("notes.txt"))
    }
}
