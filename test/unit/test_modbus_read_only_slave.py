"""Offline RTU slave codec and integration boundaries. No serial access."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ModbusReadOnlySlaveTests(unittest.TestCase):
    def test_wire_protocol(self):
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-rtu-readonly-") as work:
            output = Path(work) / "slave.exe"
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "include"),
                            str(ROOT / "test/unit/cpp/modbus_read_only_slave.cpp"),
                            "-o", str(output)], check=True, timeout=90)
            subprocess.run([str(output)], check=True, timeout=15)

    def test_role_switch_and_uart_exclusion(self):
        manager = (ROOT / "src/protocols/ProtocolManager.cpp").read_text(encoding="utf-8")
        route = (ROOT / "src/network/handlers/ProtocolRouteHandler.cpp").read_text(encoding="utf-8")
        handler = (ROOT / "src/protocols/ModbusHandler.cpp").read_text(encoding="utf-8")
        restart = manager[manager.index("ModbusRestartResult ProtocolManager::restartModbus()"):]
        self.assertLess(restart.index("!modbusHandler->canLeaveMaster()"),
                        restart.index("modbusHandler->end()"))
        self.assertIn("canSwitchModbusRole()", route)
        self.assertIn("persistModbusChange(doc, error)", route)
        reserve = manager[manager.index("bool ProtocolManager::persistModbusChange("):
                          manager.index("const char* ProtocolManager::modbusUnavailableReason()")]
        self.assertLess(reserve.index("modbusRoleGate.reserve("), reserve.index("saveProtocolConfig("))
        self.assertLess(reserve.index("saveProtocolConfig("), reserve.index("modbusRoleGate.publish("))
        self.assertIn("if (modbusRoleGate.closed()) return ModbusHandlerLease();", manager)
        self.assertLess(restart.index('if (!rtu["enabled"].as<bool>())'),
                        restart.index("getPeripheralSnapshot("))
        self.assertIn('const char* modeStr = rtu["mode"] | "master";', restart)
        self.assertIn('if (!rtu["enabled"].is<bool>())', restart)
        managed = (ROOT / "src/core/ManagedConfigApplyService.cpp").read_text(encoding="utf-8")
        self.assertIn("MODBUS_LOCAL_ROLE_REQUIRED", managed)
        self.assertGreaterEqual(managed.count("MODBUS_EXPLICIT_ENABLE_REQUIRED"), 2)
        self.assertIn('!rtu.is<JsonObjectConst>() || !rtu["enabled"].is<bool>()', reserve)
        self.assertLess(restart.index("if (!retireModbusLocked())"),
                        restart.index("MODBUS_RESTART_MIN_DRAM"))
        self.assertNotIn('role["modbusRtu"]["mode"] != "master"', restart)
        self.assertIn("if (modbusRestartReady\n#if FASTBEE_MODBUS_SLAVE_ENABLE", manager)
        self.assertIn("lease->canLeaveMaster()", manager)
        self.assertIn("manager_->persistModbusChange(document, error)", managed)
        migration = (ROOT / "src/systems/ConfigMigrationValidation.cpp").read_text(encoding="utf-8")
        self.assertIn("if(graph.modbus.master)", migration)
        self.assertIn("CoilDelayTask::Phase::ResultUnknown", handler)
        self.assertIn("CoilDelayTask::Phase::Pending", handler)
        self.assertIn("task.running || unresolved(task)", handler)
        self.assertEqual(route.count("uart.params.uart.frame.mode != 0"), 2)
        self.assertLess(restart.index("periph.params.uart.frame.mode != 0"),
                        restart.index("modbusHandler->begin(modbusConfig)"))

    def test_bound_uart_and_first_network_start(self):
        peripheral = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        storage = (ROOT / "src/core/PeripheralManagerPersistence.cpp").read_text(encoding="utf-8")
        manager = (ROOT / "src/protocols/ProtocolManager.cpp").read_text(encoding="utf-8")
        wire = (ROOT / "src/protocols/ModbusHandler.cpp").read_text(encoding="utf-8")
        boot = (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf-8")
        self.assertIn("modbusAutoStarted = result == ModbusRestartResult::Started", boot)
        self.assertIn("framework->protocolManager->startModbusIfAbsent()", boot)
        self.assertNotIn("framework->protocolManager->restartModbus()", boot)
        self.assertIn("peripheralManager.bindModbusUartSnapshot(", manager)
        self.assertIn("binding.transferTo(modbusHandler->_protocolUart)", manager)
        self.assertLess(wire.index("modbusSerial->end();", wire.index("void ModbusHandler::end()")),
                        wire.index("_protocolUart.release();"))
        self.assertIn("!_protocolUart.owns()", wire)
        for method in ("updatePeripheral", "removePeripheral", "disablePeripheral", "enablePeripheral",
                       "initHardware", "deinitHardware", "applyMutationTransactional"):
            marker = "bool PeripheralManager::" + method + "("
            start = peripheral.rindex(marker)
            body = peripheral[start:peripheral.index("\n}", start)]
            self.assertLess(body.index("RecursiveMutexGuard lock(_mutex)"),
                            body.index("modbusUartFrozenLocked("), method)
        self.assertGreaterEqual(storage.count("FastBee::ModbusUartBinding::active()"), 2)

    def test_production_lifecycle_with_fake_dependencies(self):
        manager = (ROOT / "src/protocols/ProtocolManager.cpp").read_text(encoding="utf-8")
        pm = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        def function(source, marker):
            start = source.index(marker)
            return source[start:source.index("\n}", start) + 2]
        bodies = "\n".join((
            function(pm, "bool PeripheralManager::bindModbusUartSnapshot("),
            function(pm, "bool PeripheralManager::modbusUartFrozenLocked("),
            function(manager, "ModbusRestartResult ProtocolManager::startModbusIfAbsent()"),
            function(manager, "ProtocolManager::ModbusHandlerLease ProtocolManager::acquireModbusHandlerInternal("),
            function(manager, "bool ProtocolManager::retireModbusLocked()"),
        ))
        fixture = ROOT / "test/unit/cpp/modbus_lifecycle.cpp.in"
        program = fixture.read_text(encoding="utf-8").replace("@PRODUCTION@", bodies)
        compiler = shutil.which("g++") or "D:/msys64/ucrt64/bin/g++.exe"
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-rtu-lifecycle-") as work:
            source, output = Path(work) / "lifecycle.cpp", Path(work) / "lifecycle.exe"
            source.write_text(program, encoding="utf-8")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "include"), str(source), "-o", str(output)],
                           check=True, timeout=90)
            subprocess.run([str(output)], check=True, timeout=15)

    def test_read_only_boundary(self):
        source = (ROOT / "src/protocols/ModbusHandler.cpp").read_text(encoding="utf-8")
        body = source[source.index("ModbusHandler::readSlaveSample()"):
                      source.index("String ModbusHandler::getStatus()")]
        self.assertIn("getObservation(config.slaveSourceRef", body)
        self.assertIn("!observation.bindingValid", body)
        self.assertIn("observation.stale", body)
        self.assertIn("setTransmitMode(true)", body)
        self.assertNotIn("modbusSerial->flush()", body)
        self.assertNotIn("modbusSerial->write(", body)
        self.assertIn("uart_tx_chars(", body)
        self.assertLess(body.index("uart_wait_tx_done(port, pdMS_TO_TICKS(50))"),
                        body.index("setTransmitMode(false)"))
        self.assertIn("_slaveFault.store(SlaveFault::Transmit)", body)
        self.assertIn('out["transport"]', body)
        route = (ROOT / "src/network/handlers/ModbusRouteHandler.cpp").read_text(encoding="utf-8")
        self.assertIn('pm->modbusUnavailableReason()', route)
        for forbidden in ("dataCallback", "processModbusFrame", "writeData(", "publishPollObservations"):
            self.assertNotIn(forbidden, body)
        self.assertNotIn("holdingRegisters[100]", source)
        self.assertIn('diagnostics->reason = "MODBUS_MASTER_REQUIRED"', source)
        manager = (ROOT / "src/protocols/ProtocolManager.cpp").read_text(encoding="utf-8")
        self.assertIn('shouldEnable("modbusSlave")', manager)
        self.assertIn("MODBUS_SLAVE_NOT_COMPILED", manager)
        self.assertNotIn("lease->writeData(", manager)
        self.assertIn('modbusConfig.mode == MODBUS_MASTER && rtu.containsKey("master")', manager)


if __name__ == "__main__":
    unittest.main()
