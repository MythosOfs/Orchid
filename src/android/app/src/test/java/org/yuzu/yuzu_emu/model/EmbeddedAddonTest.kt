package org.yuzu.yuzu_emu.model

import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertTrue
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
        assertEquals("EmbeddedUpdate@0", zero.disabledKey())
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
                selection.managedUpdates.map { "managed $it" }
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
                    val external = if (oldKey == "Update@65536") listOf("bucket $legacy EmbeddedUpdate@65536", "bucket $legacy ExternalUpdate@65536") else emptyList()
                    var state = load(binary!!, io, listOf("bucket $bucket $oldKey"))
                    assertEquals(legacy, state.id)
                    state = load(binary, io, state.save())
                    assertEquals(listOf("bucket $legacy Edition@65536") + external, state.buckets)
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
                    assertEquals(setOf("bucket $legacy EmbeddedUpdate@0", "bucket $legacy Edition@65536") + external,
                        state.buckets.toSet())
                    state.rows.single { it.numericVersion == 65536L }.enabled = true
                    state = load(binary, io, state.save())
                    assertEquals(native + 1, state.id)
                    assertEquals(listOf("bucket $legacy EmbeddedUpdate@0") + external, state.buckets)
                }
            }
        } finally {
            io.deleteRecursively()
        }
    }

    @Test
    fun requiredPackageStaysCheckedAndCannotBeDisabled() {
        val required = Patch(true, "Update", "", PatchType.Update.int, "", "", 65536L,
            Patch.SOURCE_EMBEDDED, false, false, true)
        assertEquals(true, required.requiredForStart)
        assertEquals(true, required.enabled)
        required.enabled = false
        assertEquals(true, required.enabled)
        assertNull(required.disabledKey())
    }

    @Test
    fun blockedRequiredExternalPackageCanBeEnabledExactlyOnce() {
        val patch = Patch(false, "Update", "1.0.0", PatchType.Update.int, "", "", 65536L,
            Patch.SOURCE_EXTERNAL, false, true, true)
        assertEquals(true, patch.canToggle)
        assertEquals(false, patch.enabled)
        assertEquals(listOf("ExternalUpdate@65536"), listOf(patch).addonSelection().disabled)
        patch.enabled = true
        assertEquals(false, patch.canToggle)
        patch.enabled = false
        assertEquals(true, patch.enabled)
        assertNull(patch.disabledKey())
    }

    @Test
    fun allLaunchFormatsPresentTheSameUsageAndPermissionsOnAndroid() {
        val path = System.getenv("ORCHID_LAUNCH_ROWS")
        assumeNotNull(path)
        var count = 0
        File(path!!).forEachLine { line ->
            val values = line.split(' ')
            val row = Patch(values[3] == "1", "Update", "", PatchType.Update.int, "", "",
                values[1].toLong(), values[0].toInt(), values[2] == "1", values[4] == "1",
                values[5] == "1")
            val shown = listOf(row).toAddonRows().single()
            assertEquals(values[3] == "1", shown.inUse)
            assertEquals(values[4] == "0", shown.enabled)
            assertEquals(values[5] == "0" || values[4] == "1", shown.canToggle)
            assertEquals(listOf(values[6]), listOf(shown).addonSelection().managedUpdates)
            assertEquals(if (shown.enabled) emptyList() else listOf(values[6]),
                listOf(shown).addonSelection().disabled)
            count++
        }
        assertTrue(count > 0)
    }

    @Test
    fun everyNativePermissionTransitionRoundTripsThroughAndroidRows() {
        val binary = System.getenv("ORCHID_TEST_BINARY")
        assumeNotNull(binary)
        val io = Files.createTempDirectory("orchid-kotlin-property").toFile()
        try {
            val trace = File(io, "matrix")
            val process = ProcessBuilder(binary!!, "[r5-addon-property]").redirectErrorStream(true)
            process.environment()["ORCHID_ADDON_MATRIX"] = trace.absolutePath
            val child = process.start()
            val log = child.inputStream.bufferedReader().readText()
            assertEquals(log, 0, child.waitFor())
            fun version(i: Int) = 65536L * (1 + i % 2)
            fun key(i: Int) = listOf("EmbeddedUpdate", "Edition", "ExternalUpdate")[i / 2] + "@" + version(i)
            fun rows(present: Int, allowed: Int, active: Int): List<Patch> = (0..5)
                .filter { present and (1 shl it) != 0 }
                .map { i ->
                    Patch(active and (1 shl i) != 0, if (i / 2 == 1) "Switch 2 Edition" else "Update",
                        "", PatchType.Update.int, "", "", version(i),
                        if (i / 2 == 2) Patch.SOURCE_EXTERNAL else Patch.SOURCE_EMBEDDED, i / 2 == 1,
                        allowed and (1 shl i) == 0)
                }.toAddonRows()
            var count = 0
            trace.forEachLine { line ->
                val fields = line.split(' ').map { it.toInt() }
                val (present, beforeAllowed, beforeActive, toggle, afterAllowed) = fields
                val afterActive = fields[5]
                val initial = rows(present, beforeAllowed, beforeActive)
                val loaded = rows(present, afterAllowed, afterActive)
                for (row in initial) {
                    if (toggle == -2) row.enabled = false
                    else if (toggle >= 0 && row.updateKey == key(toggle)) row.enabled = !row.enabled
                }
                val selection = initial.addonSelection()
                val positions = (0..5).filter { present and (1 shl it) != 0 }
                assertEquals(positions.map(::key).toSet(), selection.managedUpdates.toSet())
                assertEquals(positions.filter { afterAllowed and (1 shl it) == 0 }.map(::key).toSet(),
                    selection.disabled.toSet())
                assertEquals(selection, loaded.addonSelection())
                assertEquals(positions.filter { afterActive and (1 shl it) != 0 }.map(::key).toSet(),
                    loaded.filter { it.inUse }.map { it.updateKey }.toSet())
                ++count
            }
            assertEquals(1_119_744, count)
        } finally {
            io.deleteRecursively()
        }
    }
}
