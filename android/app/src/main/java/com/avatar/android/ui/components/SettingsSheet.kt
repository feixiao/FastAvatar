package com.avatar.android.ui.components

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.FilterChipDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.avatar.android.core.config.AppSettings
import com.avatar.android.ui.VoiceAgentViewModel
import com.avatar.android.ui.theme.AccentCyan
import com.avatar.android.ui.theme.AccentGreen
import com.avatar.android.ui.theme.AccentPurple
import com.avatar.android.ui.theme.AccentRed
import com.avatar.android.ui.theme.AccentYellow
import com.avatar.android.ui.theme.CardBorder
import com.avatar.android.ui.theme.CardDark
import com.avatar.android.ui.theme.CardElevated
import com.avatar.android.ui.theme.OnAccentGreen
import com.avatar.android.ui.theme.TextMuted
import com.avatar.android.ui.theme.TextPrimary
import com.avatar.android.ui.theme.TextSecondary

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SettingsSheet(
    appSettings: AppSettings,
    viewModel: VoiceAgentViewModel? = null,
    onSaveSettings: (
        serverUrl: String,
        isCloudConsented: Boolean,
        autoTts: Boolean,
        speechRate: Float,
        activePersona: String,
        customLlmUrl: String,
        customLlmKey: String,
        customLlmModel: String,
        engineMode: String,
        nativeLlmMode: Int,
        isWakeWordEnabled: Boolean
    ) -> Unit,
    onDismiss: () -> Unit
) {
    val context = LocalContext.current

    var engineMode by remember { mutableStateOf(appSettings.engineMode) }
    var nativeLlmMode by remember { mutableIntStateOf(appSettings.nativeLlmMode) }
    var serverUrl by remember { mutableStateOf(appSettings.serverUrl) }
    var isCloudConsented by remember { mutableStateOf(appSettings.isCloudConsented) }
    var autoTts by remember { mutableStateOf(appSettings.isAutoTtsEnabled) }
    var speechRate by remember { mutableFloatStateOf(appSettings.speechRate) }
    var activePersona by remember { mutableStateOf(appSettings.activePersona) }
    var customLlmUrl by remember { mutableStateOf(appSettings.customLlmUrl) }
    var customLlmKey by remember { mutableStateOf(appSettings.customLlmKey) }
    var customLlmModel by remember { mutableStateOf(appSettings.customLlmModel) }
    var isWakeWordEnabled by remember { mutableStateOf(appSettings.isWakeWordEnabled) }

    val asrReady by viewModel?.asrModelReady?.collectAsState() ?: remember { mutableStateOf(false) }
    val llmReady by viewModel?.llmModelReady?.collectAsState() ?: remember { mutableStateOf(false) }
    val isDownloadingAsr by viewModel?.isDownloadingAsr?.collectAsState() ?: remember { mutableStateOf(false) }
    val asrProgress by viewModel?.asrDownloadProgress?.collectAsState() ?: remember { mutableStateOf(0) }
    val asrStatus by viewModel?.asrDownloadStatus?.collectAsState() ?: remember { mutableStateOf("") }
    val isDownloadingLlm by viewModel?.isDownloadingLlm?.collectAsState() ?: remember { mutableStateOf(false) }
    val llmProgress by viewModel?.llmDownloadProgress?.collectAsState() ?: remember { mutableStateOf(0) }
    val llmStatus by viewModel?.llmDownloadStatus?.collectAsState() ?: remember { mutableStateOf("") }

    LaunchedEffect(Unit) {
        viewModel?.refreshModelStatus(context)
    }

    ModalBottomSheet(
        onDismissRequest = onDismiss,
        containerColor = CardDark
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp, vertical = 10.dp)
                .verticalScroll(rememberScrollState())
        ) {
            Text(
                text = "⚙️ 伴侣设置与运行引擎配置",
                fontSize = 18.sp,
                fontWeight = FontWeight.Bold,
                color = TextPrimary
            )
            Spacer(modifier = Modifier.height(14.dp))

            // 1. 系统运行引擎模式
            Text(
                text = "系统运行引擎模式",
                fontSize = 13.sp,
                fontWeight = FontWeight.SemiBold,
                color = AccentGreen
            )
            Spacer(modifier = Modifier.height(6.dp))
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                FilterChip(
                    selected = engineMode == AppSettings.ENGINE_HYBRID_CLOUD,
                    onClick = { engineMode = AppSettings.ENGINE_HYBRID_CLOUD },
                    label = { Text("☁️ 端云协同模式", fontSize = 11.sp) },
                    shape = RoundedCornerShape(12.dp),
                    colors = FilterChipDefaults.filterChipColors(
                        selectedContainerColor = AccentGreen,
                        selectedLabelColor = OnAccentGreen
                    )
                )
                FilterChip(
                    selected = engineMode == AppSettings.ENGINE_NATIVE_C_EDGE,
                    onClick = { engineMode = AppSettings.ENGINE_NATIVE_C_EDGE },
                    label = { Text("⚡ 纯端侧 C++ 原生全双工", fontSize = 11.sp) },
                    shape = RoundedCornerShape(12.dp),
                    colors = FilterChipDefaults.filterChipColors(
                        selectedContainerColor = AccentGreen,
                        selectedLabelColor = OnAccentGreen
                    )
                )
            }
            Spacer(modifier = Modifier.height(4.dp))
            Text(
                text = if (engineMode == AppSettings.ENGINE_HYBRID_CLOUD) {
                    "端云协同：低端侧功耗，大模型在云端或局域网，端侧 TinyVoca-zh 24kHz 合成"
                } else {
                    "纯端侧全双工：Oboe AAudio 硬件级 AEC + Silero VAD + 毫秒级打断 + MNN-LLM"
                },
                fontSize = 11.sp,
                color = TextMuted
            )

            // 1.1 纯端侧 C++ 推理后端选择
            if (engineMode == AppSettings.ENGINE_NATIVE_C_EDGE) {
                Spacer(modifier = Modifier.height(12.dp))
                Text(
                    text = "纯端侧底层大模型推理方式",
                    fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold,
                    color = AccentCyan
                )
                Spacer(modifier = Modifier.height(6.dp))
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    FilterChip(
                        selected = nativeLlmMode == AppSettings.NATIVE_LLM_MNN_LOCAL,
                        onClick = { nativeLlmMode = AppSettings.NATIVE_LLM_MNN_LOCAL },
                        label = { Text("🤖 MNN-LLM 本地神经网络", fontSize = 11.sp) },
                        shape = RoundedCornerShape(12.dp),
                        colors = FilterChipDefaults.filterChipColors(
                            selectedContainerColor = AccentCyan,
                            selectedLabelColor = Color.Black
                        )
                    )
                    FilterChip(
                        selected = nativeLlmMode == AppSettings.NATIVE_LLM_HTTP_CLOUD,
                        onClick = { nativeLlmMode = AppSettings.NATIVE_LLM_HTTP_CLOUD },
                        label = { Text("🌐 外部端点 (HttpLlmEngine)", fontSize = 11.sp) },
                        shape = RoundedCornerShape(12.dp),
                        colors = FilterChipDefaults.filterChipColors(
                            selectedContainerColor = AccentCyan,
                            selectedLabelColor = Color.Black
                        )
                    )
                }
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 2. 端侧离线模型管理面板
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(14.dp))
                    .background(CardElevated)
                    .border(1.dp, CardBorder, RoundedCornerShape(14.dp))
                    .padding(14.dp)
            ) {
                Column {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            text = "📦 端侧模型资产与状态管理",
                            fontSize = 13.sp,
                            fontWeight = FontWeight.Bold,
                            color = TextPrimary
                        )
                    }
                    Spacer(modifier = Modifier.height(10.dp))

                    // Model 1: TinyVoca-zh TTS
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text("TinyVoca-zh 24kHz 声码器", fontSize = 12.sp, color = TextPrimary, fontWeight = FontWeight.SemiBold)
                            Text("自研源滤波离线语音合成 (~21.4MB)", fontSize = 10.sp, color = TextMuted)
                        }
                        Text("✅ 内置已就绪", fontSize = 11.sp, color = AccentGreen, fontWeight = FontWeight.Bold)
                    }

                    Spacer(modifier = Modifier.height(10.dp))

                    // Model 2: Sherpa Zipformer ASR
                    Column(modifier = Modifier.fillMaxWidth()) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Sherpa Zipformer 流式 ASR", fontSize = 12.sp, color = TextPrimary, fontWeight = FontWeight.SemiBold)
                                Text("端侧流式语音识别 (~31MB)", fontSize = 10.sp, color = TextMuted)
                            }
                            if (asrReady) {
                                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                    Text("✅ 已就绪", fontSize = 11.sp, color = AccentGreen, fontWeight = FontWeight.Bold)
                                    OutlinedButton(
                                        onClick = { viewModel?.deleteAsrModel(context) },
                                        modifier = Modifier.height(28.dp),
                                        contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                                    ) {
                                        Text("清理", fontSize = 10.sp, color = AccentRed)
                                    }
                                }
                            } else {
                                Button(
                                    onClick = { viewModel?.downloadAsrModel(context) },
                                    enabled = !isDownloadingAsr,
                                    modifier = Modifier.height(28.dp),
                                    colors = ButtonDefaults.buttonColors(containerColor = AccentGreen, contentColor = OnAccentGreen),
                                    contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                                ) {
                                    Text(if (isDownloadingAsr) "下载中" else "下载 ASR", fontSize = 10.sp)
                                }
                            }
                        }
                        if (isDownloadingAsr) {
                            Spacer(modifier = Modifier.height(6.dp))
                            LinearProgressIndicator(
                                progress = { (asrProgress / 100f).coerceIn(0f, 1f) },
                                modifier = Modifier.fillMaxWidth().height(4.dp),
                                color = AccentGreen,
                                trackColor = CardDark
                            )
                            Spacer(modifier = Modifier.height(2.dp))
                            Text(asrStatus, fontSize = 9.sp, color = AccentGreen)
                        }
                    }

                    Spacer(modifier = Modifier.height(10.dp))

                    // Model 3: Qwen2.5-0.5B MNN-LLM
                    Column(modifier = Modifier.fillMaxWidth()) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text("Qwen2.5-0.5B MNN 大模型", fontSize = 12.sp, color = TextPrimary, fontWeight = FontWeight.SemiBold)
                                Text("端侧轻量神经网络思考模型 (~554MB)", fontSize = 10.sp, color = TextMuted)
                            }
                            if (llmReady) {
                                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                    Text("✅ 已就绪", fontSize = 11.sp, color = AccentGreen, fontWeight = FontWeight.Bold)
                                    OutlinedButton(
                                        onClick = { viewModel?.deleteLlmModel(context) },
                                        modifier = Modifier.height(28.dp),
                                        contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                                    ) {
                                        Text("清理", fontSize = 10.sp, color = AccentRed)
                                    }
                                }
                            } else {
                                Button(
                                    onClick = { viewModel?.downloadLlmModel(context) },
                                    enabled = !isDownloadingLlm,
                                    modifier = Modifier.height(28.dp),
                                    colors = ButtonDefaults.buttonColors(containerColor = AccentCyan, contentColor = Color.Black),
                                    contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                                ) {
                                    Text(if (isDownloadingLlm) "下载中" else "下载大模型", fontSize = 10.sp)
                                }
                            }
                        }
                        if (isDownloadingLlm) {
                            Spacer(modifier = Modifier.height(6.dp))
                            LinearProgressIndicator(
                                progress = { (llmProgress / 100f).coerceIn(0f, 1f) },
                                modifier = Modifier.fillMaxWidth().height(4.dp),
                                color = AccentCyan,
                                trackColor = CardDark
                            )
                            Spacer(modifier = Modifier.height(2.dp))
                            Text(llmStatus, fontSize = 9.sp, color = AccentCyan)
                        }
                    }
                }
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 3. 人设选择
            Text(
                text = "陪伴人设与音色风格",
                fontSize = 13.sp,
                fontWeight = FontWeight.SemiBold,
                color = AccentGreen
            )
            Spacer(modifier = Modifier.height(6.dp))
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                val personas = listOf(
                    "companion" to "知心伴侣 (御姐音)",
                    "pet" to "元气小猫 (少女音)",
                    "jarvis" to "高效幕僚 (男声)",
                    "roaster" to "毒舌损友 (损友音)"
                )
                personas.forEach { (id, label) ->
                    FilterChip(
                        selected = activePersona == id,
                        onClick = { activePersona = id },
                        label = { Text(label, fontSize = 10.sp) },
                        shape = RoundedCornerShape(12.dp),
                        colors = FilterChipDefaults.filterChipColors(
                            selectedContainerColor = AccentGreen,
                            selectedLabelColor = OnAccentGreen
                        )
                    )
                }
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 4. 语音播报设置
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column {
                    Text(text = "语音回复自动朗读 (TTS)", fontSize = 14.sp, color = TextPrimary)
                    Text(text = "助手回复时通过扬声器播放语音", fontSize = 11.sp, color = TextSecondary)
                }
                Switch(
                    checked = autoTts,
                    onCheckedChange = { autoTts = it },
                    colors = SwitchDefaults.colors(checkedThumbColor = AccentGreen, checkedTrackColor = AccentGreen.copy(alpha = 0.4f))
                )
            }

            Spacer(modifier = Modifier.height(8.dp))

            Text(
                text = "语速调节: ${String.format("%.1f", speechRate)}x",
                fontSize = 12.sp,
                color = TextSecondary
            )
            Slider(
                value = speechRate,
                onValueChange = { speechRate = it },
                valueRange = 0.8f..1.6f,
                steps = 7,
                colors = SliderDefaults.colors(
                    thumbColor = AccentGreen,
                    activeTrackColor = AccentGreen
                )
            )

            Spacer(modifier = Modifier.height(16.dp))

            // 离线语音唤醒 (Wake Word / KWS)
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(text = "离线语音唤醒 (Wake Word)", fontSize = 14.sp, color = TextPrimary)
                    Text(
                        text = "支持呼唤 \"你好 Avatar\" / \"小精灵\" / \"你好小助手\" 自动唤醒并倾听",
                        fontSize = 11.sp,
                        color = TextSecondary
                    )
                }
                Switch(
                    checked = isWakeWordEnabled,
                    onCheckedChange = {
                        isWakeWordEnabled = it
                        viewModel?.setWakeWordEnabled(it)
                    },
                    colors = SwitchDefaults.colors(
                        checkedThumbColor = AccentGreen,
                        checkedTrackColor = AccentGreen.copy(alpha = 0.4f)
                    )
                )
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 5. 云端实时处理授权
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(text = "云端开放式对话授权", fontSize = 14.sp, color = TextPrimary)
                    Text(
                        text = "开启后开放式问题连接云端/大模型；本地车控与记忆始终在端侧安全闭环",
                        fontSize = 11.sp,
                        color = TextSecondary
                    )
                }
                Spacer(modifier = Modifier.width(10.dp))
                Switch(
                    checked = isCloudConsented,
                    onCheckedChange = { isCloudConsented = it },
                    colors = SwitchDefaults.colors(checkedThumbColor = AccentGreen)
                )
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 6. 服务器地址配置
            Text(
                text = "云端网关服务地址 (Avatar Gateway)",
                fontSize = 13.sp,
                fontWeight = FontWeight.SemiBold,
                color = AccentGreen
            )
            Spacer(modifier = Modifier.height(6.dp))
            OutlinedTextField(
                value = serverUrl,
                onValueChange = { serverUrl = it },
                modifier = Modifier.fillMaxWidth(),
                placeholder = { Text("http://192.168.x.x:8088", color = TextMuted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = AccentGreen,
                    unfocusedBorderColor = CardBorder,
                    focusedTextColor = TextPrimary,
                    unfocusedTextColor = TextPrimary
                ),
                singleLine = true
            )
            Spacer(modifier = Modifier.height(6.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                OutlinedButton(
                    onClick = { serverUrl = "http://10.0.2.2:8088" },
                    colors = ButtonDefaults.outlinedButtonColors(contentColor = TextSecondary)
                ) {
                    Text("模拟器 (10.0.2.2)", fontSize = 10.sp)
                }
                OutlinedButton(
                    onClick = { serverUrl = "http://127.0.0.1:8088" },
                    colors = ButtonDefaults.outlinedButtonColors(contentColor = TextSecondary)
                ) {
                    Text("本机 (127.0.0.1)", fontSize = 10.sp)
                }
            }

            Spacer(modifier = Modifier.height(16.dp))

            // 7. 自定义外部大模型端点 (可选)
            Text(
                text = "直连大模型端点 (可选: Ollama / DeepSeek / OpenAI / LM Studio)",
                fontSize = 13.sp,
                fontWeight = FontWeight.SemiBold,
                color = AccentGreen
            )
            Spacer(modifier = Modifier.height(6.dp))
            OutlinedTextField(
                value = customLlmUrl,
                onValueChange = { customLlmUrl = it },
                modifier = Modifier.fillMaxWidth(),
                placeholder = { Text("例如: http://192.168.1.100:11434/v1", color = TextMuted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = AccentGreen,
                    unfocusedBorderColor = CardBorder,
                    focusedTextColor = TextPrimary,
                    unfocusedTextColor = TextPrimary
                ),
                singleLine = true
            )
            Spacer(modifier = Modifier.height(6.dp))
            OutlinedTextField(
                value = customLlmModel,
                onValueChange = { customLlmModel = it },
                modifier = Modifier.fillMaxWidth(),
                placeholder = { Text("模型名称: 例如 qwen2.5:7b 或 deepseek-chat", color = TextMuted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = AccentGreen,
                    unfocusedBorderColor = CardBorder,
                    focusedTextColor = TextPrimary,
                    unfocusedTextColor = TextPrimary
                ),
                singleLine = true
            )
            Spacer(modifier = Modifier.height(6.dp))
            OutlinedTextField(
                value = customLlmKey,
                onValueChange = { customLlmKey = it },
                modifier = Modifier.fillMaxWidth(),
                placeholder = { Text("API Key (如果需要)", color = TextMuted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = AccentGreen,
                    unfocusedBorderColor = CardBorder,
                    focusedTextColor = TextPrimary,
                    unfocusedTextColor = TextPrimary
                ),
                singleLine = true
            )

            Spacer(modifier = Modifier.height(20.dp))

            Button(
                onClick = {
                    onSaveSettings(
                        serverUrl,
                        isCloudConsented,
                        autoTts,
                        speechRate,
                        activePersona,
                        customLlmUrl,
                        customLlmKey,
                        customLlmModel,
                        engineMode,
                        nativeLlmMode,
                        isWakeWordEnabled
                    )
                    onDismiss()
                },
                colors = ButtonDefaults.buttonColors(containerColor = AccentGreen, contentColor = OnAccentGreen),
                modifier = Modifier
                    .fillMaxWidth()
                    .height(48.dp),
                shape = RoundedCornerShape(16.dp)
            ) {
                Text("保存设置", fontWeight = FontWeight.Bold, fontSize = 14.sp)
            }

            Spacer(modifier = Modifier.height(20.dp))
        }
    }
}
