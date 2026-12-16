package com.doomsday.app

import android.content.Context
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Tab
import androidx.compose.material3.TabRow
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.LifecycleOwner
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        DoomsdayBridge.nativeInitDataDir(filesDir.absolutePath)
        setContent {
            MaterialTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    DoomsdayApp()
                }
            }
        }
    }
}

private fun safeName(context: Context, uri: Uri): String {
    var name = "import.bin"
    context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
        if (c.moveToFirst()) {
            val idx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME)
            if (idx >= 0) c.getString(idx)?.let { name = it }
        }
    }
    return FileNameUtil.sanitizeFileName(name)
}

private fun copyUriToDir(context: Context, uri: Uri, dir: File): File {
    dir.mkdirs()
    val out = File(dir, safeName(context, uri))
    context.contentResolver.openInputStream(uri)?.use { input ->
        out.outputStream().use { output -> input.copyTo(output) }
    } ?: throw IllegalStateException("Cannot open selected file")
    return out
}

@Composable
fun DoomsdayApp() {
    val context = LocalContext.current
    val lifecycleOwner = context as LifecycleOwner
    val scope = rememberCoroutineScope()
    val mainHandler = remember { Handler(Looper.getMainLooper()) }
    val prefs = remember { context.getSharedPreferences("doomsday", Context.MODE_PRIVATE) }

    var tab by remember { mutableStateOf(0) }
    var busy by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf("Ready. Everything runs locally on this device.") }

    // Model state.
    var modelPath by remember { mutableStateOf(prefs.getString("model_path", "") ?: "") }
    var modelLoaded by remember { mutableStateOf(false) }
    var nCtx by remember { mutableStateOf(prefs.getString("n_ctx", "1024") ?: "1024") }
    var threads by remember { mutableStateOf(prefs.getString("threads", "4") ?: "4") }
    var contextInfo by remember { mutableStateOf("") }
    var modelCapabilities by remember { mutableStateOf("") }

    // Chat state.
    var prompt by remember { mutableStateOf("") }
    var maxTokens by remember { mutableStateOf("128") }
    var temperature by remember { mutableStateOf("0.7") }
    var useKnowledge by remember { mutableStateOf(prefs.getBoolean("use_knowledge", false)) }
    var answer by remember { mutableStateOf("") }
    var generating by remember { mutableStateOf(false) }

    // Conversation state.
    var conversationId by remember { mutableStateOf(prefs.getString("conversation_id", "") ?: "") }
    var conversationList by remember { mutableStateOf("") }
    var history by remember { mutableStateOf("") }
    var showConversations by remember { mutableStateOf(false) }

    // Knowledge state.
    var kbStats by remember { mutableStateOf("") }
    var kbQuery by remember { mutableStateOf("") }
    var kbResult by remember { mutableStateOf("") }

    val modelPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            scope.launch {
                busy = true
                status = "Copying model into app storage..."
                try {
                    val file = withContext(Dispatchers.IO) {
                        copyUriToDir(context, uri, File(context.filesDir, "models"))
                    }
                    modelPath = file.absolutePath
                    modelLoaded = false
                    prefs.edit().putString("model_path", modelPath).apply()
                    status = "Model imported: ${file.name}. Tap Load model."
                } catch (e: Exception) {
                    status = "Import failed: ${e.message}"
                }
                busy = false
            }
        }
    }

    val documentPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            scope.launch {
                busy = true
                kbResult = "Importing document..."
                try {
                    val result = withContext(Dispatchers.IO) {
                        val file = copyUriToDir(context, uri, File(context.filesDir, "knowledge_imports"))
                        DoomsdayBridge.nativeKnowledgeIngest(file.absolutePath, file.name)
                    }
                    kbResult = result
                    kbStats = withContext(Dispatchers.IO) { DoomsdayBridge.nativeKnowledgeStats() }
                } catch (e: Exception) {
                    kbResult = "Import failed: ${e.message}"
                }
                busy = false
            }
        }
    }

    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_STOP) DoomsdayBridge.nativeCancelGeneration()
            if (event == Lifecycle.Event.ON_DESTROY) DoomsdayBridge.nativeUnloadModel()
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }

    LaunchedEffect(conversationId) {
        answer = ""
        conversationList = withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationList() }
        history = if (conversationId.isNotEmpty()) {
            withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationLoad(conversationId) }
        } else {
            ""
        }
    }

    Column(modifier = Modifier.fillMaxSize()) {
        Text(
            text = "PROJECT DOOMSDAY",
            style = MaterialTheme.typography.headlineSmall,
            modifier = Modifier.padding(16.dp)
        )
        TabRow(selectedTabIndex = tab) {
            Tab(selected = tab == 0, onClick = { tab = 0 }, text = { Text("Model") })
            Tab(selected = tab == 1, onClick = { tab = 1 }, text = { Text("Chat") })
            Tab(selected = tab == 2, onClick = { tab = 2 }, text = { Text("Knowledge") })
        }

        when (tab) {
            0 -> Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Text("Import a local GGUF model. The file is copied into the app's private storage.")
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(onClick = { modelPicker.launch(arrayOf("*/*")) }, enabled = !busy) {
                        Text("Import model")
                    }
                    Button(
                        onClick = {
                            scope.launch {
                                busy = true
                                status = "Loading model..."
                                val err = withContext(Dispatchers.IO) {
                                    DoomsdayBridge.nativeLoadModel(
                                        modelPath,
                                        nCtx.toIntOrNull() ?: 1024,
                                        threads.toIntOrNull() ?: 4
                                    )
                                }
                                if (err.isEmpty()) {
                                    modelLoaded = true
                                    status = "Model loaded: ${File(modelPath).name}"
                                    contextInfo = withContext(Dispatchers.IO) { DoomsdayBridge.nativeContextInfo() }
                                } else {
                                    modelLoaded = false
                                    status = err
                                }
                                busy = false
                            }
                        },
                        enabled = !busy && modelPath.isNotEmpty()
                    ) {
                        Text("Load model")
                    }
                    Button(
                        onClick = {
                            DoomsdayBridge.nativeUnloadModel()
                            modelLoaded = false
                            contextInfo = ""
                            status = "Model unloaded."
                        },
                        enabled = !busy && modelLoaded
                    ) {
                        Text("Unload")
                    }
                }
                Button(
                    onClick = {
                        scope.launch {
                            busy = true
                            status = "Applying context settings..."
                            val err = withContext(Dispatchers.IO) {
                                DoomsdayBridge.nativeSetContextSettings(
                                    nCtx.toIntOrNull() ?: 1024,
                                    threads.toIntOrNull() ?: 4
                                )
                            }
                            status = if (err.isEmpty()) "Context settings applied." else err
                            prefs.edit().putString("n_ctx", nCtx).putString("threads", threads).apply()
                            contextInfo = withContext(Dispatchers.IO) { DoomsdayBridge.nativeContextInfo() }
                            busy = false
                        }
                    },
                    enabled = !busy && modelLoaded
                ) {
                    Text("Apply context settings")
                }
                Text("Selected: ${if (modelPath.isEmpty()) "(none)" else modelPath}")
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    OutlinedTextField(
                        value = nCtx,
                        onValueChange = { nCtx = it },
                        label = { Text("Context (n_ctx)") },
                        modifier = Modifier.weight(1f),
                        enabled = !busy
                    )
                    OutlinedTextField(
                        value = threads,
                        onValueChange = { threads = it },
                        label = { Text("Threads") },
                        modifier = Modifier.weight(1f),
                        enabled = !busy
                    )
                }
                if (contextInfo.isNotEmpty()) Text("Context: $contextInfo")
                Button(
                    onClick = {
                        scope.launch {
                            modelCapabilities = withContext(Dispatchers.IO) { DoomsdayBridge.nativeModelCapabilities() }
                        }
                    },
                    enabled = !busy && modelLoaded
                ) {
                    Text("Show capabilities and resource usage")
                }
                if (modelCapabilities.isNotEmpty()) {
                    Card { Text(modelCapabilities, modifier = Modifier.padding(12.dp)) }
                }
                Text(if (busy) "Working..." else status)
            }

            1 -> Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Text(
                    if (modelLoaded) "Model ready: ${File(modelPath).name}"
                    else "Load a model on the Model tab first."
                )
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
                    Button(onClick = {
                        scope.launch {
                            val id = withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationCreate() }
                            if (!id.startsWith("ERROR")) {
                                conversationId = id
                                prefs.edit().putString("conversation_id", id).apply()
                                history = ""
                                answer = ""
                            }
                        }
                    }, enabled = !busy) { Text("New chat") }
                    Box {
                        Button(onClick = { showConversations = true }, enabled = !busy) { Text("Chats") }
                        DropdownMenu(expanded = showConversations, onDismissRequest = { showConversations = false }) {
                            conversationList.lines().filter { it.isNotBlank() }.forEach { line ->
                                val id = line.substringBefore('\t')
                                val title = line.substringAfter('\t', id)
                                DropdownMenuItem(text = { Text(title) }, onClick = {
                                    conversationId = id
                                    prefs.edit().putString("conversation_id", id).apply()
                                    showConversations = false
                                })
                            }
                        }
                    }
                }
                if (history.isNotEmpty()) {
                    Card {
                        Text(history, modifier = Modifier.padding(12.dp))
                    }
                }
                OutlinedTextField(
                    value = prompt,
                    onValueChange = { prompt = it },
                    label = { Text("Prompt") },
                    modifier = Modifier.fillMaxWidth(),
                    minLines = 3,
                    enabled = !busy
                )
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    OutlinedTextField(
                        value = maxTokens,
                        onValueChange = { maxTokens = it },
                        label = { Text("Max tokens") },
                        modifier = Modifier.weight(1f),
                        enabled = !busy
                    )
                    OutlinedTextField(
                        value = temperature,
                        onValueChange = { temperature = it },
                        label = { Text("Temperature") },
                        modifier = Modifier.weight(1f),
                        enabled = !busy
                    )
                }
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Switch(checked = useKnowledge, onCheckedChange = { useKnowledge = it; prefs.edit().putBoolean("use_knowledge", useKnowledge).apply() }, enabled = !busy)
                    Text("Use offline knowledge base (RAG)")
                }
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(
                        onClick = {
                            scope.launch {
                                busy = true
                                generating = true
                                answer = ""
                                if (conversationId.isEmpty()) {
                                    val newId = withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationCreate() }
                                    if (!newId.startsWith("ERROR")) {
                                        conversationId = newId
                                        prefs.edit().putString("conversation_id", newId).apply()
                                    }
                                }
                                val result = withContext(Dispatchers.IO) {
                                    val sb = StringBuilder()
                                    DoomsdayBridge.nativeGenerateConversationStreaming(
                                        conversationId,
                                        prompt,
                                        maxTokens.toIntOrNull() ?: 128,
                                        temperature.toFloatOrNull() ?: 0.7f,
                                        useKnowledge,
                                        object : TokenCallback {
                                            override fun onToken(piece: String) {
                                                sb.append(piece)
                                                val snapshot = sb.toString()
                                                mainHandler.post { answer = snapshot }
                                            }
                                        }
                                    )
                                }
                                answer = result
                                history = withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationLoad(conversationId) }
                                conversationList = withContext(Dispatchers.IO) { DoomsdayBridge.nativeConversationList() }
                                prompt = ""
                                generating = false
                                busy = false
                            }
                        },
                        enabled = !busy && modelLoaded && prompt.isNotBlank()
                    ) {
                        Text("Generate")
                    }
                    Button(
                        onClick = { DoomsdayBridge.nativeCancelGeneration() },
                        enabled = generating
                    ) {
                        Text("Stop")
                    }
                }
                if (answer.isNotEmpty()) {
                    Card {
                        Text(answer, modifier = Modifier.padding(12.dp))
                    }
                }
            }

            else -> Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                LaunchedEffect(Unit) {
                    kbStats = withContext(Dispatchers.IO) { DoomsdayBridge.nativeKnowledgeStats() }
                }
                Text("Offline knowledge base. Import documents and search them without Internet access.")
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(onClick = { documentPicker.launch(arrayOf("*/*")) }, enabled = !busy) {
                        Text("Import document")
                    }
                    Button(
                        onClick = {
                            scope.launch {
                                kbStats = withContext(Dispatchers.IO) { DoomsdayBridge.nativeKnowledgeStats() }
                            }
                        },
                        enabled = !busy
                    ) {
                        Text("Refresh stats")
                    }
                }
                Text("Statistics: $kbStats")
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(
                        onClick = {
                            scope.launch {
                                kbResult = withContext(Dispatchers.IO) { DoomsdayBridge.nativeKnowledgeList() }
                            }
                        },
                        enabled = !busy
                    ) {
                        Text("List documents")
                    }
                }
                OutlinedTextField(
                    value = kbQuery,
                    onValueChange = { kbQuery = it },
                    label = { Text("Search the local knowledge base") },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy
                )
                Button(
                    onClick = {
                        scope.launch {
                            kbResult = "Searching..."
                            kbResult = withContext(Dispatchers.IO) {
                                DoomsdayBridge.nativeKnowledgeSearch(kbQuery)
                            }
                        }
                    },
                    enabled = !busy && kbQuery.isNotBlank()
                ) {
                    Text("Search")
                }
                if (kbResult.isNotEmpty()) {
                    Card {
                        Text(kbResult, modifier = Modifier.padding(12.dp))
                    }
                }
                Spacer(modifier = Modifier.height(8.dp))
                Text("Import status: $status")
            }
        }
    }
}
