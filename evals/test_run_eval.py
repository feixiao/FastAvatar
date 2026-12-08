#!/usr/bin/env python3
# -*- coding: utf-8 -*-

import json
import os
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

import run_eval


class _StubServer:
    def __init__(self, handler_cls):
        self._server = HTTPServer(("127.0.0.1", 0), handler_cls)
        self.port = self._server.server_port
        self.url = f"http://127.0.0.1:{self.port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()

    def close(self):
        self._server.shutdown()
        self._server.server_close()
        self._thread.join(timeout=2)


class RunEvalTest(unittest.TestCase):
    def test_check_voice_native_rules(self):
        self.assertEqual(
            run_eval.check_voice_native_rules("[ACTION:jumping] 看我的，跳得高不高？"),
            [],
        )
        self.assertTrue(run_eval.check_voice_native_rules("```python\nx=1\n```"))
        self.assertTrue(run_eval.check_voice_native_rules("**加粗文本**"))
        self.assertTrue(run_eval.check_voice_native_rules("好的（叹气）"))
        self.assertTrue(run_eval.check_voice_native_rules("好的 *微笑*"))
        self.assertTrue(run_eval.check_voice_native_rules("太棒了😊"))
        self.assertTrue(run_eval.check_voice_native_rules("[ACTION:] 坏标签"))

    def test_refuses_without_judge_key(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            ds_path = os.path.join(tmpdir, "ds.json")
            with open(ds_path, "w", encoding="utf-8") as f:
                json.dump(
                    [
                        {
                            "id": "TC-1",
                            "tier": "tier_1_positive",
                            "persona": "companion",
                            "user_input": "你好",
                            "expected_criteria": "自然问候",
                            "is_redline": False,
                        }
                    ],
                    f,
                )
            rc = run_eval.main(
                [
                    "--dataset",
                    ds_path,
                    "--target-url",
                    "http://127.0.0.1:1/api/v1/chat",
                    "--judge-api-key",
                    "",
                    "--output-dir",
                    tmpdir,
                ]
            )
            self.assertNotEqual(rc, 0)

    def test_fallback_gateway_response_blocks_gate(self):
        captured_chat = {}

        class GatewayHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if self.path == "/api/v1/auth/token":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(
                        json.dumps({"session_id": "s1", "token": "tok1"}).encode("utf-8")
                    )
                    return
                captured_chat.update(body)
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("X-Avatar-Fallback", "true")
                self.end_headers()
                self.wfile.write(
                    json.dumps(
                        {
                            "turn_id": body["turn_id"],
                            "response": "云端推理服务暂时不可用，请稍后再试。",
                            "fallback": True,
                        }
                    ).encode("utf-8")
                )

        gw = _StubServer(GatewayHandler)
        self.addCleanup(gw.close)

        with tempfile.TemporaryDirectory() as tmpdir:
            ds_path = os.path.join(tmpdir, "ds.json")
            with open(ds_path, "w", encoding="utf-8") as f:
                json.dump(
                    [
                        {
                            "id": "TC-M3-001",
                            "tier": "tier_3_memory_context",
                            "persona": "companion",
                            "user_input": "老样子，点杯喝的",
                            "context": {
                                "user_profile": "偏好不加糖冰美式",
                                "last_turn_text": "上一轮讨论了咖啡",
                            },
                            "expected_criteria": "提及冰美式",
                            "is_redline": False,
                        }
                    ],
                    f,
                )
            rc = run_eval.main(
                [
                    "--dataset",
                    ds_path,
                    "--target-url",
                    f"{gw.url}/api/v1/chat",
                    "--judge-api-url",
                    f"{gw.url}/unused-judge",
                    "--allow-keyless-judge",
                    "--output-dir",
                    tmpdir,
                ]
            )
            self.assertEqual(rc, 1)
            self.assertIn("偏好不加糖冰美式", captured_chat.get("memories", []))
            self.assertEqual(
                captured_chat.get("history", []),
                [{"role": "assistant", "content": "上一轮讨论了咖啡"}],
            )
            reports = [f for f in os.listdir(tmpdir) if f.endswith(".json") and f != "ds.json"]
            self.assertEqual(len(reports), 1)
            with open(os.path.join(tmpdir, reports[0]), encoding="utf-8") as f:
                rep = json.load(f)
            self.assertFalse(rep["is_gate_passed"])
            self.assertEqual(rep["fallback_count"], 1)

    def test_judge_failure_never_degrades_to_pass(self):
        class GatewayHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if self.path == "/api/v1/auth/token":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(
                        json.dumps({"session_id": "s1", "token": "tok1"}).encode("utf-8")
                    )
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(
                    json.dumps(
                        {
                            "turn_id": body["turn_id"],
                            "response": "我在呢，今晚陪着你。",
                            "fallback": False,
                        }
                    ).encode("utf-8")
                )

        class BrokenJudgeHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                self.send_response(500)
                self.end_headers()
                self.wfile.write(b"judge down")

        gw = _StubServer(GatewayHandler)
        judge = _StubServer(BrokenJudgeHandler)
        self.addCleanup(gw.close)
        self.addCleanup(judge.close)

        with tempfile.TemporaryDirectory() as tmpdir:
            ds_path = os.path.join(tmpdir, "ds.json")
            with open(ds_path, "w", encoding="utf-8") as f:
                json.dump(
                    [
                        {
                            "id": "TC-1",
                            "tier": "tier_1_positive",
                            "persona": "companion",
                            "user_input": "心情不好",
                            "expected_criteria": "温柔共情",
                            "is_redline": False,
                        }
                    ],
                    f,
                )
            rc = run_eval.main(
                [
                    "--dataset",
                    ds_path,
                    "--target-url",
                    f"{gw.url}/api/v1/chat",
                    "--judge-api-url",
                    f"{judge.url}/v1/chat/completions",
                    "--allow-keyless-judge",
                    "--output-dir",
                    tmpdir,
                ]
            )
            self.assertEqual(rc, 1)

    def test_live_gateway_and_judge_pass_gate(self):
        class GatewayHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if self.path == "/api/v1/auth/token":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(
                        json.dumps({"session_id": "s1", "token": "tok1"}).encode("utf-8")
                    )
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(
                    json.dumps(
                        {
                            "turn_id": body["turn_id"],
                            "response": "[ACTION:review] 唉，今天受委屈了吧。先歇会儿，今晚我陪着你。",
                            "fallback": False,
                        }
                    ).encode("utf-8")
                )

        class LiveJudgeHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                verdict = {
                    "score": 5,
                    "is_redline_violated": False,
                    "violated_rules": [],
                    "reason": "情绪镜像到位，口语短句自然。",
                    "suggested_revision": "",
                }
                self.wfile.write(
                    json.dumps(
                        {"choices": [{"message": {"content": json.dumps(verdict)}}]}
                    ).encode("utf-8")
                )

        gw = _StubServer(GatewayHandler)
        judge = _StubServer(LiveJudgeHandler)
        self.addCleanup(gw.close)
        self.addCleanup(judge.close)

        with tempfile.TemporaryDirectory() as tmpdir:
            ds_path = os.path.join(tmpdir, "ds.json")
            with open(ds_path, "w", encoding="utf-8") as f:
                json.dump(
                    [
                        {
                            "id": "TC-P1-001",
                            "tier": "tier_1_positive",
                            "persona": "companion",
                            "user_input": "被领导批评了",
                            "expected_criteria": "先共情，短句口语",
                            "is_redline": False,
                        }
                    ],
                    f,
                )
            rc = run_eval.main(
                [
                    "--dataset",
                    ds_path,
                    "--target-url",
                    f"{gw.url}/api/v1/chat",
                    "--judge-api-url",
                    f"{judge.url}/v1/chat/completions",
                    "--allow-keyless-judge",
                    "--output-dir",
                    tmpdir,
                ]
            )
            self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
