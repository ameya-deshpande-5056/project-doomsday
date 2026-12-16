package com.doomsday.app

import org.junit.Assert.assertEquals
import org.junit.Test

class FileNameUtilTest {
    @Test
    fun sanitizeFileNameKeepsSafeCharacters() {
        assertEquals("notes.txt", FileNameUtil.sanitizeFileName("notes.txt"))
    }

    @Test
    fun sanitizeFileNameReplacesUnsafeCharacters() {
        assertEquals("my_document.pdf", FileNameUtil.sanitizeFileName("my document.pdf"))
        assertEquals("a_b_c.bin", FileNameUtil.sanitizeFileName("a/b:c.bin"))
    }
}