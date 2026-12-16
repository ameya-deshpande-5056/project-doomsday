package com.doomsday.app

import android.content.Intent
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertNotNull
import org.junit.Test

class AppLaunchSmokeTest {
    @Test
    fun appLaunchesWithoutCrashing() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val intent = Intent(context, MainActivity::class.java).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        val activity = InstrumentationRegistry.getInstrumentation().startActivitySync(intent)
        assertNotNull(activity)
        activity?.finish()
    }
}