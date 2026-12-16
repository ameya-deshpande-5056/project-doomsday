package com.doomsday.app

import androidx.test.runner.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

@RunWith(AndroidJUnit4::class)
class ConversationPersistenceTest {
    @Before
    fun setup() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        DoomsdayBridge.nativeInitDataDir(File(context.filesDir, "doomsday-test").absolutePath)
    }

    @Test
    fun createLoadAndListConversation() {
        val id = DoomsdayBridge.nativeConversationCreate()
        assertTrue("conversation create failed: $id", !id.startsWith("ERROR"))
        val loaded = DoomsdayBridge.nativeConversationLoad(id)
        assertTrue("conversation load failed: $loaded", !loaded.startsWith("ERROR"))
        val list = DoomsdayBridge.nativeConversationList()
        assertTrue("conversation list missing id: $list", list.contains(id))
    }

    @Test
    fun createdConversationSurvivesRepeatedLoad() {
        val id = DoomsdayBridge.nativeConversationCreate()
        assertTrue("conversation create failed: $id", !id.startsWith("ERROR"))
        val first = DoomsdayBridge.nativeConversationLoad(id)
        val second = DoomsdayBridge.nativeConversationLoad(id)
        assertTrue("first load failed: $first", !first.startsWith("ERROR"))
        assertTrue("second load failed: $second", !second.startsWith("ERROR"))
        assertTrue("conversation list missing id", DoomsdayBridge.nativeConversationList().contains(id))
    }
}