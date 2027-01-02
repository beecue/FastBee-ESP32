import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from test.unit.test_screen_panel_contract import braced_block

ROOT = Path(__file__).resolve().parents[2]
HANDLER = (ROOT / "src/network/handlers/McpConfigRouteHandler.cpp").read_text(encoding="utf-8")
SERVICE_H = (ROOT / "include/core/ManagedMaintenanceService.h").read_text(encoding="utf-8")
SERVICE_CPP = (ROOT / "src/core/ManagedMaintenanceService.cpp").read_text(encoding="utf-8")
CONNECTOR = (ROOT / "web-src/modules/ai/ai-mcp-connector.js").read_text(encoding="utf-8")
TOOLS = (ROOT / "web-src/modules/ai/ai-mcp-tools.js").read_text(encoding="utf-8")
AI_RUNTIME = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")


class McpMaintenanceContractTests(unittest.TestCase):
    def test_fixed_maintenance_routes_do_not_expose_arbitrary_requests(self):
        for route in (
            "/api/mcp/maintenance/execute",
            "/api/mcp/maintenance/operations/",
            "/api/mcp/maintenance/ota",
        ):
            self.assertIn(route, HANDLER)
        self.assertIn("beginOTA", HANDLER)
        self.assertIn("writeData", HANDLER)
        self.assertIn("endOTA", HANDLER)
        for forbidden in ("job.url", "job.method", "job.path"):
            self.assertNotIn(forbidden, HANDLER)

    def test_connector_forwards_only_typed_maintenance_jobs(self):
        for job_type in ("device.maintenance.execute", "device.maintenance.read"):
            self.assertIn(job_type, CONNECTOR)
        for field in ("action", "target", "parameters", "channel"):
            self.assertIn(field, CONNECTOR)
        self.assertIn("maintenanceFirmware", CONNECTOR)
        self.assertIn("arrayBuffer", CONNECTOR)
        self.assertIn("MAINTENANCE_UPLOAD_REQUIRED", CONNECTOR)
        self.assertIn("pagehide", CONNECTOR)
        self.assertNotIn("execute_device_maintenance", braced_block(TOOLS, "var MODEL_TOOLS ="))

    def test_model_catalog_cannot_invoke_high_risk_maintenance(self):
        self.assertNotIn("execute_device_maintenance", braced_block(TOOLS, "var MODEL_TOOLS ="))
        for route in ("/api/system/restart", "/api/system/factory-reset", "/api/ota"):
            self.assertNotIn(route, CONNECTOR)

    def test_ai_page_maintenance_flow_uses_only_connector_channel(self):
        self.assertIn("runMaintenance", AI_RUNTIME)
        self.assertIn("'DEVICE_BROWSER'", AI_RUNTIME)
        for helper in ("readGlobalRevision", "prepareMaintenanceOta", "setMaintenanceSecrets",
                       "requestMaintenanceConfirmation", "executeMaintenance", "clearMaintenanceLocal"):
            self.assertIn(helper, AI_RUNTIME)
        self.assertNotIn("execute_device_maintenance", AI_RUNTIME)
        for forbidden in ("/api/system/restart", "/api/system/factory-reset", "/api/ota"):
            self.assertNotIn(forbidden, AI_RUNTIME)

    def test_ota_upload_route_responds_only_on_the_last_body_chunk(self):
        # C1：多分片 body 只在最后一片（index+len>=total）响应，中间片只写不发响应，
        # 否则 64KiB 上传会对同一 request 重复 send 且最终结果不可达。
        body = braced_block(HANDLER, "void McpConfigRouteHandler::handleMaintenanceOta(")
        self.assertIn("const bool lastChunk = index + len >= total;", body)
        self.assertIn("if (!lastChunk) return;", body)
        self.assertEqual(1, body.count("sendDocument("))
        self.assertEqual(body.count("ctx_->sendBadRequest"),
                         body.count("if (lastChunk) ctx_->sendBadRequest"))

    def test_ota_upload_stall_timeout_and_final_size_mismatch_cancel(self):
        # I3：UPLOAD_REQUIRED 必须有有界停滞超时（millis 回绕安全），超时转 UNKNOWN 并
        # otaCancel；final 尺寸不符也必须 cancel，不得永久占用 OPERATION_IN_PROGRESS。
        self.assertIn("kOtaUploadStallTimeoutMs", SERVICE_H)
        self.assertIn("nowMillis", SERVICE_H)
        self.assertIn("millis()", SERVICE_CPP)
        write = braced_block(SERVICE_CPP, "bool ManagedMaintenanceService::writeOta(")
        mismatch = write.index("current->receivedBytes != current->expectedBytes")
        conflict = write.index("OTA_SIZE_CONFLICT", mismatch)
        self.assertIn("otaCancel", write[mismatch:conflict])

    def test_native_maintenance_group_runs_under_unity(self):
        compiler = shutil.which("g++")
        fallback = Path("D:/msys64/ucrt64/bin/g++.exe")
        if not compiler and fallback.exists():
            compiler = str(fallback)
        json_headers = list((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        unity = ROOT / ".pio/libdeps/native/Unity/src"
        if not compiler or not json_headers or not (unity / "unity.c").exists():
            self.skipTest("g++, ArduinoJson and Unity sources are required")
        with tempfile.TemporaryDirectory(prefix="fastbee-mcp-maintenance-") as temporary:
            directory = Path(temporary)
            main = directory / "main.cpp"
            main.write_text(
                "#include <unity.h>\n"
                "void setUp() {}\nvoid tearDown() {}\n"
                "void test_mcp_maintenance_group();\n"
                "int main() { UNITY_BEGIN(); test_mcp_maintenance_group(); return UNITY_END(); }\n",
                encoding="utf-8")
            binary = directory / "mcp-maintenance.exe"
            environment = dict(os.environ)
            environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
            build = subprocess.run([
                compiler, "-std=c++17", "-DUNIT_TEST",
                "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
                f"-I{json_headers[0].parent}", f"-I{unity}",
                str(main), str(ROOT / "test/test_mcp_maintenance.cpp"),
                str(ROOT / "src/core/ManagedConfigRevision.cpp"),
                str(ROOT / "src/utils/SharedJsonSerializer.cpp"),
                str(unity / "unity.c"),
                "-o", str(binary),
            ], capture_output=True, text=True, encoding="utf-8", errors="replace",
                timeout=120, env=environment)
            self.assertEqual(0, build.returncode, build.stdout + build.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True,
                                 encoding="utf-8", errors="replace", timeout=15, env=environment)
            self.assertEqual(0, run.returncode, run.stdout + run.stderr)
            self.assertIn("0 Failures 0 Ignored", run.stdout)


if __name__ == "__main__":
    unittest.main()
