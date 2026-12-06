package com.avatar.android.core

import com.avatar.android.core.cloud.CloudClient
import com.avatar.android.core.cloud.CloudConnectionState
import kotlinx.coroutines.flow.toList
import kotlinx.coroutines.runBlocking
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class CloudClientTest {

    private lateinit var mockServer: MockWebServer
    private lateinit var client: CloudClient

    @Before
    fun setUp() {
        mockServer = MockWebServer()
        mockServer.start()
        client = CloudClient(
            serverUrl = mockServer.url("").toString().removeSuffix("/"),
            userId = "user_test",
            deviceId = "pixel_10_dev",
            clientType = "pixel_10"
        )
    }

    @After
    fun tearDown() {
        mockServer.shutdown()
    }

    @Test
    fun testAcquireToken_WithoutConsent_FailsImmediately() = runBlocking {
        val res = client.acquireSessionToken(cloudConsent = false)
        assertTrue(res.isFailure)
        assertEquals(CloudConnectionState.DISCONNECTED, client.state)
    }

    @Test
    fun testAcquireToken_WithConsent_Succeeds() = runBlocking {
        mockServer.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setBody("""
                    {
                        "session_id": "room_test_123",
                        "room_name": "room_test_123",
                        "token": "jwt_token_sample",
                        "expires_in_seconds": 300
                    }
                """.trimIndent())
        )

        val res = client.acquireSessionToken(cloudConsent = true)
        assertTrue(res.isSuccess)
        assertEquals("room_test_123", client.currentRoom)
        assertEquals("jwt_token_sample", client.currentToken)
        assertEquals(CloudConnectionState.CONNECTED, client.state)

        // Audio gate must remain muted by default
        assertTrue(client.isAudioMuted)
    }

    @Test
    fun testAudioGate_OpensOnlyDuringActiveTurn() = runBlocking {
        mockServer.enqueue(
            MockResponse().setResponseCode(200).setBody("""
                {
                    "session_id": "room_gate",
                    "room_name": "room_gate",
                    "token": "tok",
                    "expires_in_seconds": 300
                }
            """.trimIndent())
        )
        client.acquireSessionToken(cloudConsent = true)

        // Default: muted
        assertTrue(client.isAudioMuted)

        // Turn starts: media gate opens
        val started = client.startTurn("turn_1")
        assertTrue(started)
        assertFalse(client.isAudioMuted)

        // Turn finishes: media gate re-mutes
        client.finishTurn("turn_1")
        assertTrue(client.isAudioMuted)
    }

    @Test
    fun testInterruptActiveTurn_InstantlyMutesAudioAndNotifiesServer() = runBlocking {
        mockServer.enqueue(
            MockResponse().setResponseCode(200).setBody("""
                {
                    "session_id": "room_interrupt",
                    "room_name": "room_interrupt",
                    "token": "tok",
                    "expires_in_seconds": 300
                }
            """.trimIndent())
        )
        client.acquireSessionToken(cloudConsent = true)
        client.startTurn("turn_active")
        assertFalse(client.isAudioMuted)

        mockServer.enqueue(MockResponse().setResponseCode(200).setBody("""{"status":"ok"}"""))

        val interruptRes = client.interruptActiveTurn("turn_active", "barge_in")
        assertTrue(interruptRes.isSuccess)
        // Audio must be muted instantly
        assertTrue(client.isAudioMuted)

        val recordedRequest = mockServer.takeRequest() // auth token request
        assertEquals("/api/v1/auth/token", recordedRequest.path)
        val interruptReq = mockServer.takeRequest() // interrupt request
        assertEquals("/api/v1/session/interrupt", interruptReq.path)
        assertEquals("Bearer tok", interruptReq.getHeader("Authorization"))
        val body = interruptReq.body.readUtf8()
        assertTrue(body.contains("room_interrupt"))
        assertTrue(body.contains("turn_active"))
    }

    @Test
    fun testStreamChatMessage_GatewayMode_SendsBearerAndStreamsChunks() = runBlocking {
        mockServer.enqueue(
            MockResponse().setResponseCode(200).setBody("""
                {
                    "session_id": "room_stream",
                    "room_name": "room_stream",
                    "token": "bearer_tok_xyz",
                    "expires_in_seconds": 300
                }
            """.trimIndent())
        )
        client.acquireSessionToken(cloudConsent = true)

        mockServer.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "text/event-stream")
                .setBody(
                    "data: {\"turn_id\":\"turn_s1\",\"chunk\":\"你好，\"}\n\n" +
                    "data: {\"turn_id\":\"turn_s1\",\"chunk\":\"Pixel 10！\"}\n\n" +
                    "data: {\"turn_id\":\"turn_s1\",\"done\":true,\"latency_ms\":42}\n\n"
                )
        )

        val chunks = client.streamChatMessage(
            turnId = "turn_s1",
            message = "测试流式",
            persona = "companion"
        ).toList()

        assertEquals(listOf("你好，", "Pixel 10！"), chunks)

        mockServer.takeRequest() // token request
        val chatReq = mockServer.takeRequest()
        assertEquals("/api/v1/chat", chatReq.path)
        assertEquals("Bearer bearer_tok_xyz", chatReq.getHeader("Authorization"))
        val reqBody = chatReq.body.readUtf8()
        assertTrue(reqBody.contains("\"stream\":true"))
    }
}
