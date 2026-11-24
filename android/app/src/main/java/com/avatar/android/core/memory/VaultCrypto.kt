package com.avatar.android.core.memory

import android.os.Build
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Log
import java.security.KeyStore
import java.security.SecureRandom
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

interface VaultCrypto {
    fun encrypt(plaintext: ByteArray): ByteArray
    fun decrypt(encryptedPayload: ByteArray): ByteArray
    fun isEncrypted(data: ByteArray): Boolean
}

/**
 * Hardware-backed AES-256-GCM encryption implementation using Android KeyStore (TEE / StrongBox).
 * Automatically falls back to standard Java Cryptography Architecture (JCA) when running in JVM unit tests.
 */
class KeyStoreVaultCrypto(
    private val keyAlias: String = DEFAULT_KEY_ALIAS,
    private val forceSoftwareFallback: Boolean = false
) : VaultCrypto {

    companion object {
        private const val TAG = "KeyStoreVaultCrypto"
        const val DEFAULT_KEY_ALIAS = "avatar_memory_vault_v1"
        private const val ANDROID_KEYSTORE = "AndroidKeyStore"
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
        private const val GCM_IV_LENGTH = 12
        private const val GCM_TAG_LENGTH = 128

        val MAGIC_HEADER = byteArrayOf(0x41, 0x56, 0x4D, 0x31) // "AVM1"

        private val SOFTWARE_KEYS = java.util.concurrent.ConcurrentHashMap<String, SecretKey>()
    }

    private val secureRandom = SecureRandom()
    private var softwareFallbackKey: SecretKey? = null

    init {
        ensureKeyInitialized()
    }

    private fun ensureKeyInitialized() {
        if (forceSoftwareFallback) {
            initSoftwareKey()
            return
        }

        try {
            val keyStore = KeyStore.getInstance(ANDROID_KEYSTORE)
            keyStore.load(null)
            if (!keyStore.containsAlias(keyAlias)) {
                val keyGenerator = KeyGenerator.getInstance(
                    KeyProperties.KEY_ALGORITHM_AES,
                    ANDROID_KEYSTORE
                )
                val spec = KeyGenParameterSpec.Builder(
                    keyAlias,
                    KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
                )
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .setKeySize(256)
                    .setRandomizedEncryptionRequired(false) // We manage 12-byte IV explicitly
                    .build()
                keyGenerator.init(spec)
                keyGenerator.generateKey()
                Log.i(TAG, "Generated hardware AES-256-GCM key in AndroidKeyStore: $keyAlias")
            }
        } catch (e: Throwable) {
            // JVM host unit test runner or device without AndroidKeyStore provider
            Log.w(TAG, "AndroidKeyStore not available, switching to software AES-256 fallback: ${e.message}")
            initSoftwareKey()
        }
    }

    private fun initSoftwareKey() {
        softwareFallbackKey = SOFTWARE_KEYS.computeIfAbsent(keyAlias) {
            val keyGen = KeyGenerator.getInstance("AES")
            keyGen.init(256, secureRandom)
            keyGen.generateKey()
        }
    }

    private fun getSecretKey(): SecretKey {
        softwareFallbackKey?.let { return it }
        return try {
            val keyStore = KeyStore.getInstance(ANDROID_KEYSTORE)
            keyStore.load(null)
            val entry = keyStore.getEntry(keyAlias, null) as? KeyStore.SecretKeyEntry
            entry?.secretKey ?: throw IllegalStateException("Key alias $keyAlias not found in AndroidKeyStore")
        } catch (e: Throwable) {
            initSoftwareKey()
            softwareFallbackKey ?: throw IllegalStateException("Failed to initialize fallback key", e)
        }
    }

    override fun isEncrypted(data: ByteArray): Boolean {
        if (data.size < MAGIC_HEADER.size) return false
        for (i in MAGIC_HEADER.indices) {
            if (data[i] != MAGIC_HEADER[i]) return false
        }
        return true
    }

    override fun encrypt(plaintext: ByteArray): ByteArray {
        val iv = ByteArray(GCM_IV_LENGTH)
        secureRandom.nextBytes(iv)

        val cipher = Cipher.getInstance(TRANSFORMATION)
        val spec = GCMParameterSpec(GCM_TAG_LENGTH, iv)
        cipher.init(Cipher.ENCRYPT_MODE, getSecretKey(), spec)
        val ciphertext = cipher.doFinal(plaintext)

        // Envelope: MAGIC (4 bytes) + IV_LEN (1 byte) + IV (12 bytes) + CIPHERTEXT
        val result = ByteArray(MAGIC_HEADER.size + 1 + iv.size + ciphertext.size)
        System.arraycopy(MAGIC_HEADER, 0, result, 0, MAGIC_HEADER.size)
        result[MAGIC_HEADER.size] = iv.size.toByte()
        System.arraycopy(iv, 0, result, MAGIC_HEADER.size + 1, iv.size)
        System.arraycopy(ciphertext, 0, result, MAGIC_HEADER.size + 1 + iv.size, ciphertext.size)
        return result
    }

    override fun decrypt(encryptedPayload: ByteArray): ByteArray {
        if (!isEncrypted(encryptedPayload)) {
            throw IllegalArgumentException("Payload does not have AVM1 magic header")
        }
        val headerLen = MAGIC_HEADER.size
        val ivLen = encryptedPayload[headerLen].toInt() and 0xFF
        if (ivLen != GCM_IV_LENGTH || encryptedPayload.size < headerLen + 1 + ivLen) {
            throw IllegalArgumentException("Corrupted payload: invalid IV length $ivLen")
        }

        val iv = ByteArray(ivLen)
        System.arraycopy(encryptedPayload, headerLen + 1, iv, 0, ivLen)

        val cipherOffset = headerLen + 1 + ivLen
        val cipherLen = encryptedPayload.size - cipherOffset
        val ciphertext = ByteArray(cipherLen)
        System.arraycopy(encryptedPayload, cipherOffset, ciphertext, 0, cipherLen)

        val cipher = Cipher.getInstance(TRANSFORMATION)
        val spec = GCMParameterSpec(GCM_TAG_LENGTH, iv)
        cipher.init(Cipher.DECRYPT_MODE, getSecretKey(), spec)
        return cipher.doFinal(ciphertext)
    }
}
