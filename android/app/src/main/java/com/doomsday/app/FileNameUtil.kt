package com.doomsday.app

object FileNameUtil {
    fun sanitizeFileName(name: String): String =
        name.replace(Regex("[^A-Za-z0-9._-]"), "_")
}