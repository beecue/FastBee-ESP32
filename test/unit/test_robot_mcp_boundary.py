"""Keep the separately authorized robot link out of device and cloud MCP catalogs."""

import json
import os
from pathlib import Path
import re
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SHARED = "web-src/modules/ai/ai-mcp-tools.js"
VENDOR = "docs/.vitepress/theme/components/DeviceAssistant/vendor/ai-mcp-tools.js"
REGISTRY = ("springboot/fastbee-ai-mcp/src/main/java/com/fastbee/mcp/tool/"
            "FastBeeToolRegistry.java")

# Only inspect identifiers and parameter names, never descriptions or example text.
MOTION = re.compile(
    r"cmdvel|gimbal|jog|beep|servo(?:s?[12]|angle)|twist|verifiedlink|"
    r"(?:robot|microros|chassis|drive|motion|ros)(?:control|drive|command|permit|proof|lease|"
    r"authority|auth|enable|speed|velocity|move|arm|actuate|setpoint|motion|link|record)|"
    r"(?:grant|authorize|acquire|release|issue|drive|move|arm|enable|control|command)"
    r"(?:robot|chassis|drive|motion|ros)|(?:set|write|run)(?:motor|wheel|velocity|pwm)"
)
DIRECT = re.compile(
    r"/api/robot(?:/|\b)|\bRobot::handleRequest\b|\b(?:RobotRos(?:Link|Gateway|Authority)|"
    r"RobotVerifiedLink|robotMotionCommand|registerRobotAuxHardware)\b"
)


def forbidden(name):
    return bool(MOTION.search(re.sub("[^a-z0-9]", "", name.lower())))


def external(variable, sibling, relative):
    required = os.environ.get("FASTBEE_REQUIRE_CROSS_REPO", "0")
    if required not in ("0", "1"):
        raise ValueError("FASTBEE_REQUIRE_CROSS_REPO must be 0 or 1")
    override = os.environ.get(variable)
    if override is not None and not override.strip():
        raise ValueError(f"{variable} must point to a checkout")
    root = Path(override) if override else ROOT.parent / sibling
    if not root.exists() and override is None and required == "0":
        raise unittest.SkipTest(f"optional {sibling} checkout unavailable")
    return (root / relative).read_text(encoding="utf-8")


class RobotMcpBoundary(unittest.TestCase):
    def setUp(self):
        tools = json.loads((ROOT / "test/fixtures/mcp/device-ai-tools-v1.json").read_text(
            encoding="utf-8"))["tools"]
        self.model = set(tools)
        self.assertIn("get_device_status", self.model)
        for name, spec in tools.items():
            self.check_names([name, *spec["properties"]])
        self.shared = (ROOT / SHARED).read_text(encoding="utf-8")
        trusted = re.search(r"\bTRUSTED_ONLY_TOOLS\s*=\s*\[([^]]+)\]", self.shared)
        self.assertIsNotNone(trusted)
        self.trusted = re.findall(r"""['"]([^'"]+)['"]""", trusted[1])
        self.assertIn("execute_device_maintenance", self.trusted)
        self.check_names(self.trusted)

    def check_names(self, names):
        self.assertEqual([], [name for name in names if forbidden(name)])

    def test_firmware_and_browser(self):
        bridge = (ROOT / "src/core/AiMcpToolBridge.cpp").read_text(encoding="utf-8")
        route = (ROOT / "src/network/handlers/McpConfigRouteHandler.cpp").read_text(encoding="utf-8")
        for source in (bridge, route, self.shared):
            self.assertIsNone(DIRECT.search(source), "MCP must not dispatch a robot request")
        names = re.search(r"AiMcpToolBridge::toolNames\(\)[^{]*\{[^{}]*\{([^}]+)\}", bridge)
        self.assertIsNotNone(names)
        native = set(re.findall(r'"([^"]+)"', names[1]))
        self.assertIn("get_device_status", native)
        self.assertFalse(native - self.model, native - self.model)
        mapping = re.search(r"\bMODEL_TOOLS\s*=\s*\{([^}]+)\}", self.shared)
        self.assertIsNotNone(mapping)
        self.assertCountEqual(self.model, re.findall(r"""['"]?(\w+)['"]?\s*:\s*\[""", mapping[1]))
        self.check_names(re.findall(r"""['"](\w+)['"]""", mapping[1]))

    def test_doc_uses_reviewed_tools(self):
        vendor = external("FASTBEE_DOC_REPO", "FastBee-doc", VENDOR)
        self.assertTrue(self.shared == vendor, "regenerate the Doc vendor copy from the firmware")

    def test_admin_including_trusted_and_gateway_tools(self):
        source = external("FASTBEE_ADMIN_REPO", "fastbee-admin", REGISTRY)
        constants = dict(re.findall(r'\bString\s+(\w+)\s*=\s*"([^"]+)"\s*;', source))
        specs = re.search(r"\bSPECS\s*=\s*List\.of\((.*?)\)\s*;", source, re.S)
        self.assertIsNotNone(specs)
        entries = re.findall(
            r"\b(?:new\s+FastBeeToolSpec|readTool|draftTool|readDocumentTool)\s*\(\s*([^,]+),",
            specs[1])
        names = [json.loads(value) if value.startswith('"') else constants[value.strip()]
                 for value in entries]
        self.check_names(names)
        gateway = {"fastbee_gateway_" + suffix for suffix in
                   ("chat", "scheme", "scheme_plan", "official", "query", "draft", "result")}
        # The released Admin and the coordinated Edge extension have distinct,
        # exact catalogs. Never accept a partial extension or unknown alias.
        if "fastbee_gateway_scheme" not in names:
            gateway = {"fastbee_gateway_chat"}
        self.assertCountEqual(names, self.model | set(self.trusted) | gateway)

    def test_control_and_permit_aliases(self):
        for name in ("cmd_vel", "robotDrive", "set_gimbal", "jogAcquire", "rosPermit",
                     "authorize_motion", "micro_ros_command", "servo_s2", "verifiedLink"):
            self.assertTrue(forbidden(name), name)
        self.check_names(["releaseSession", "get_device_status", "read_robot_status",
                          "list_hardware_profiles", "get_motion_sensor", "micro_ros_version",
                          "configure_runtime_features", "get_configuration_operation"])
