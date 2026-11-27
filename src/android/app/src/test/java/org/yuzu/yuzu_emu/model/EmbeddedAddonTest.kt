package org.yuzu.yuzu_emu.model

import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assume.assumeNotNull
import org.junit.Test

class EmbeddedAddonTest {
    private fun patch(version: Long, edition: Boolean, active: Boolean, disabled: Boolean) =
        Patch(active, if (edition) "Switch 2 Edition" else "Update", "", PatchType.Update.int,
            "", "", version, Patch.SOURCE_EMBEDDED, edition, disabled)

    @Test
    fun implicitVersionsKeepTheirEligibility() {
        assertNull(patch(42, true, false, false).disabledKey())
        assertEquals("Edition@42", patch(42, true, false, true).disabledKey())
    }

    @Test
    fun embeddedVersionZeroKeepsItsNumericKey() {
        val zero = patch(0, false, true, false)
        zero.enabled = false
        assertEquals("Update@0", zero.disabledKey())
        zero.enabled = true
        assertNull(zero.disabledKey())
    }

    @Test
    fun sameDisplayVersionKeepsBothEmbeddedVersions() {
        val code = patch(65536, true, true, false)
        val data = patch(131072, true, true, false)
        assertEquals(listOf(code, data), listOf(code, data, code).toAddonRows())
    }

    private data class State(val id: Long, val rows: List<Patch>, val buckets: List<String>) {
        fun save(): List<String> {
            val selection = rows.addonSelection()
            return buckets + "apply $id" + selection.disabled.map { "disabled $it" } +
                selection.embeddedUpdates.map { "managed $it" }
        }
    }

    private fun load(binary: String, io: File, request: List<String>): State {
        File(io, "request").writeText(request.joinToString("\n", postfix = "\n"))
        val process = ProcessBuilder(binary, "[.kotlin-addon-storage]").redirectErrorStream(true)
        process.environment()["ORCHID_ADDON_TEST_IO"] = io.absolutePath
        val child = process.start()
        val log = child.inputStream.bufferedReader().readText()
        assertEquals(log, 0, child.waitFor())
        val lines = File(io, "response").readLines()
        val rows = lines.filter { it.startsWith("patch ") }.map {
            val fields = it.split(' ')
            patch(fields[1].toLong(), fields[2] == "1", fields[3] == "1", fields[4] == "1")
        }
        return State(lines.single { it.startsWith("id ") }.substringAfter(' ').toLong(),
            rows.toAddonRows(), lines.filter { it.startsWith("bucket ") })
    }

    @Test
    fun loadSaveAndToggleAcrossNativeStorageBuckets() {
        val binary = System.getenv("ORCHID_TEST_BINARY")
        assumeNotNull(binary)
        val io = Files.createTempDirectory("orchid-kotlin-addons").toFile()
        try {
            val legacy = 0x0100ABCD00010000L
            val native = 0x0400ABCD00010000L
            for (bucket in listOf(legacy, legacy + 1, native, native + 1)) {
                for (oldKey in listOf("Update@65536", "Edition@65536")) {
                    var state = load(binary!!, io, listOf("bucket $bucket $oldKey"))
                    assertEquals(legacy, state.id)
                    state = load(binary, io, state.save())
                    assertEquals(listOf("bucket $legacy Edition@65536"), state.buckets)
                    state.rows.single { it.numericVersion == 65536L }.enabled = true
                    state = load(binary, io, state.save())
                    assertEquals(native + 1, state.id)
                    assertEquals(true, state.rows.all { it.enabled })
                    state = load(binary, io, state.save())
                    assertEquals(native + 1, state.id)
                    state.rows.single { it.numericVersion == 0L }.enabled = false
                    state.rows.single { it.numericVersion == 65536L }.enabled = false
                    state = load(binary, io, state.save())
                    assertEquals(legacy, state.id)
                    assertEquals(setOf("bucket $legacy Update@0", "bucket $legacy Edition@65536"),
                        state.buckets.toSet())
                    state.rows.single { it.numericVersion == 65536L }.enabled = true
                    state = load(binary, io, state.save())
                    assertEquals(native + 1, state.id)
                    assertEquals(listOf("bucket $legacy Update@0"), state.buckets)
                }
            }
        } finally {
            io.deleteRecursively()
        }
    }
}
