package com.avatar.android.core.audio

import android.content.Context
import android.util.Log
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream

object TinyVocaAssetHelper {
    private const val TAG = "TinyVocaAssetHelper"
    private const val ASSET_SUBDIR = "tiny-voca-zh"
    private val ASSET_FILES = listOf("config.json", "pinyin_dict.json", "model.onnx")

    /**
     * Extracts assets from APK assets/tiny-voca-zh to context.filesDir/tiny-voca-zh.
     * Returns the absolute directory path, or null if assets are missing.
     */
    fun ensureAssetsExtracted(context: Context): String? {
        val destDir = File(context.filesDir, ASSET_SUBDIR)
        if (!destDir.exists()) {
            destDir.mkdirs()
        }

        try {
            var needExtract = false
            for (filename in ASSET_FILES) {
                val targetFile = File(destDir, filename)
                if (!targetFile.exists() || targetFile.length() == 0L) {
                    needExtract = true
                    break
                }
            }

            if (!needExtract) {
                return destDir.absolutePath
            }

            Log.i(TAG, "Extracting TinyVoca assets to ${destDir.absolutePath}...")
            val assetManager = context.assets

            for (filename in ASSET_FILES) {
                val targetFile = File(destDir, filename)
                val assetPath = "$ASSET_SUBDIR/$filename"
                var input: InputStream? = null
                var output: FileOutputStream? = null
                try {
                    input = assetManager.open(assetPath)
                    output = FileOutputStream(targetFile)
                    val buffer = ByteArray(64 * 1024)
                    var bytesRead: Int
                    while (input.read(buffer).also { bytesRead = it } != -1) {
                        output.write(buffer, 0, bytesRead)
                    }
                    output.flush()
                    Log.i(TAG, "Extracted $filename (${targetFile.length()} bytes)")
                } finally {
                    input?.close()
                    output?.close()
                }
            }
            return destDir.absolutePath
        } catch (e: Exception) {
            Log.e(TAG, "Failed to extract TinyVoca assets from APK: ${e.message}", e)
            return if (File(destDir, "model.onnx").exists()) destDir.absolutePath else null
        }
    }
}
