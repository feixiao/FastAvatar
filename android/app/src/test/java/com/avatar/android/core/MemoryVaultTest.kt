package com.avatar.android.core

import com.avatar.android.core.memory.MemoryAction
import com.avatar.android.core.memory.MemoryVault
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File

class MemoryVaultTest {

    private lateinit var tempFile: File
    private lateinit var vault: MemoryVault
    private val deviceId = "pixel_10_test_device"

    @Before
    fun setUp() {
        tempFile = File.createTempFile("test_memory", ".json")
        vault = MemoryVault(tempFile, deviceId)
    }

    @After
    fun tearDown() {
        tempFile.delete()
    }

    @Test
    fun testTwoPhaseCommit_StageThenConfirm() {
        // Phase 1: Oral command stages memory
        val cmdRes = vault.parseMemoryCommand("帮我记一下我喜欢喝冰美式")
        assertEquals(MemoryAction.STAGE, cmdRes.action)
        assertNotNull(vault.pendingMemory)
        assertEquals("我喜欢喝冰美式", vault.pendingMemory?.content)

        // Verify NOT yet in persistent storage before confirmation
        assertEquals(0, vault.getAll().size)

        // Phase 2: User confirms
        val saved = vault.confirmPendingMemory()
        assertNotNull(saved)
        assertNull(vault.pendingMemory)

        // Verify now persisted
        val list = vault.getAll()
        assertEquals(1, list.size)
        assertEquals("我喜欢喝冰美式", list[0].content)
        assertEquals(deviceId, list[0].deviceId)
    }

    @Test
    fun testTwoPhaseCommit_StageThenReject() {
        vault.parseMemoryCommand("记住我妈妈的生日是5月2日")
        assertNotNull(vault.pendingMemory)

        vault.rejectPendingMemory()
        assertNull(vault.pendingMemory)
        assertEquals(0, vault.getAll().size)
    }

    @Test
    fun testDeleteMemory_RemovesPermanently() {
        val item = vault.addDirect("我喜欢黑色")
        assertEquals(1, vault.getAll().size)

        val deleted = vault.delete(item.id)
        assertTrue(deleted)
        assertEquals(0, vault.getAll().size)
        assertNull(vault.getById(item.id))
    }

    @Test
    fun testDeviceIsolation_PixelVsMac() {
        vault.addDirect("Pixel独有记忆条目")

        // Create vault with another deviceId on same file
        val macVault = MemoryVault(tempFile, "mac_studio_m2")
        // Mac vault should NOT see Pixel's memories
        assertEquals(0, macVault.getAll().size)

        macVault.addDirect("Mac独有记忆条目")
        assertEquals(1, macVault.getAll().size)
        assertEquals("Mac独有记忆条目", macVault.getAll()[0].content)

        // Reload pixel vault
        val reloadedPixelVault = MemoryVault(tempFile, deviceId)
        assertEquals(1, reloadedPixelVault.getAll().size)
        assertEquals("Pixel独有记忆条目", reloadedPixelVault.getAll()[0].content)
    }

    @Test
    fun testFileIsEncryptedWithMagicHeader() {
        vault.addDirect("重要个人隐私: 银行卡尾号8888")
        assertTrue(vault.isFileEncrypted())

        val rawBytes = tempFile.readBytes()
        assertTrue(rawBytes.size > 16)
        // Verify AVM1 magic header
        assertEquals('A'.code.toByte(), rawBytes[0])
        assertEquals('V'.code.toByte(), rawBytes[1])
        assertEquals('M'.code.toByte(), rawBytes[2])
        assertEquals('1'.code.toByte(), rawBytes[3])

        // Verify plaintext is NOT visible in the file bytes
        val rawString = String(rawBytes, java.nio.charset.StandardCharsets.ISO_8859_1)
        org.junit.Assert.assertFalse(rawString.contains("银行卡尾号8888"))

        // Verify reload decrypts properly
        val reloaded = MemoryVault(tempFile, deviceId)
        assertEquals(1, reloaded.getAll().size)
        assertEquals("重要个人隐私: 银行卡尾号8888", reloaded.getAll()[0].content)
    }

    @Test
    fun testTransparentMigrationFromLegacyPlaintext() {
        // 1. Manually write legacy plaintext JSON file
        val legacyJson = """
            [
                {"id":"legacy_1","content":"这是旧版本明文记忆条目","category":"preference","deviceId":"$deviceId","timestamp":1700000000000}
            ]
        """.trimIndent()
        tempFile.writeText(legacyJson, java.nio.charset.StandardCharsets.UTF_8)

        // 2. Load into MemoryVault - should seamlessly parse plaintext
        val legacyVault = MemoryVault(tempFile, deviceId)
        assertEquals(1, legacyVault.getAll().size)
        assertEquals("这是旧版本明文记忆条目", legacyVault.getAll()[0].content)

        // 3. Persist new item - should automatically migrate file to encrypted AVM1
        legacyVault.addDirect("新增加密记忆条目")
        assertTrue(legacyVault.isFileEncrypted())

        // 4. Reload from encrypted file
        val reloaded = MemoryVault(tempFile, deviceId)
        val all = reloaded.getAll()
        assertEquals(2, all.size)
        assertTrue(all.any { it.content == "这是旧版本明文记忆条目" })
        assertTrue(all.any { it.content == "新增加密记忆条目" })
    }

    @Test
    fun testCorruptedOrTamperedPayloadHandling() {
        vault.addDirect("防篡改验证记忆")
        assertTrue(vault.isFileEncrypted())

        // Tamper with the ciphertext
        val rawBytes = tempFile.readBytes()
        rawBytes[rawBytes.size - 1] = (rawBytes[rawBytes.size - 1].toInt() xor 0xFF).toByte()
        tempFile.writeBytes(rawBytes)

        // Loading tampered file should fail decryption gracefully without crashing
        val tamperedVault = MemoryVault(tempFile, deviceId)
        assertEquals(0, tamperedVault.getAll().size)
    }
}
