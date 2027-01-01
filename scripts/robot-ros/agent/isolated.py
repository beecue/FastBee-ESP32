"""Run only as PID 1 of the throwaway namespaces created by jazzy.py."""
import contextlib
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import sys
import time


TOPIC = "/fastbee/jazzy_probe/int32"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def isolate(outer):
    require(os.getpid() == 1 and len(outer) == 3, "Missing private PID namespace")
    for name, parent in zip(("net", "ipc", "mnt"), outer):
        require(os.readlink("/proc/self/ns/" + name) != parent, "Shared namespace " + name)
    require([name for _, name in socket.if_nameindex()] == ["lo"], "External interface present")
    # Fast DDS uses POSIX shared memory in addition to sockets.
    subprocess.run(["mount", "-n", "-t", "tmpfs", "-o", "mode=1777,size=64m", "tmpfs", "/dev/shm"],
                   timeout=5, check=True)
    subprocess.run(["ip", "link", "set", "dev", "lo", "up"], timeout=5, check=True)
    subprocess.run(["ip", "link", "set", "dev", "lo", "multicast", "on"], timeout=5, check=True)
    require(os.environ.get("ROS_DOMAIN_ID") == "20" and os.environ.get("ROS_DISTRO") == "jazzy"
            and os.environ.get("RMW_IMPLEMENTATION") == "rmw_fastrtps_cpp", "Unexpected ROS environment")


def reap(process):
    if process.poll() is None:
        process.kill()
    process.wait(timeout=4)


def command(client, request, expected, timeout=8):
    print(">", request, flush=True)
    client.stdin.write((request + "\n").encode())
    client.stdin.flush()
    require(select.select([client.stdout], [], [], timeout)[0], "Client timeout on " + request)
    response = client.stdout.readline(128)
    print("<", response, flush=True)
    require(response == (expected + "\n").encode(), "Client failed " + request)


def stop_agent(agent, data):
    require(agent.poll() is None, "Unexpected Agent termination")
    agent.send_signal(signal.SIGINT)
    data["agentExit"].append(agent.wait(timeout=6))


def probe_qos(qos):
    # A matched reader need not have been discovered by the writer yet.
    # Request that writer's bounded history without resending any probe.
    return qos.QoSProfile(history=qos.HistoryPolicy.KEEP_LAST, depth=4,
                          reliability=qos.ReliabilityPolicy.RELIABLE,
                          durability=qos.DurabilityPolicy.TRANSIENT_LOCAL)


def observe(mode, agent_exe, probe_exe, data):
    # Import middleware only after all isolation checks succeed.
    import tty
    import rclpy
    from rclpy import qos
    from std_msgs.msg import Int32

    with contextlib.ExitStack() as stack:
        rclpy.init(args=[])
        stack.callback(rclpy.shutdown)
        node = rclpy.create_node("fastbee_jazzy_observer", enable_rosout=False, start_parameter_services=False)
        stack.callback(node.destroy_node)
        sub = node.create_subscription(Int32, TOPIC, lambda msg: data["observed"].append(msg.data), probe_qos(qos))
        stack.callback(node.destroy_subscription, sub)

        def wait_until(condition, seconds, description):
            deadline = time.monotonic() + seconds
            while not condition():
                require(time.monotonic() < deadline, description)
                rclpy.spin_once(node, timeout_sec=0.05)
                require(data["observed"] == data["acknowledged"][:len(data["observed"])],
                        "Unexpected, stale or duplicate payload")

        def publishers(count):
            # The reader can retain a crashed participant until its DDS lease expires.
            wait_until(lambda: sub.get_publisher_count() == count, 35 if count == 0 else 12,
                       "Publisher count did not reach " + str(count))
            data["publishers"].append(sub.get_publisher_count())

        publishers(0)
        if mode == "serial":
            master, slave = os.openpty()
            stack.callback(os.close, master)
            stack.callback(os.close, slave)
            tty.setraw(slave)
            path = os.ttyname(slave)
            require(path.startswith("/dev/pts/") and path[9:].isdigit(), "Expected virtual serial slave")
            transport = ["serial", "-D", path, "-b", "921600"]
            probe_arg = "pty:" + str(master)
            inherited = (master,)
        else:
            require(mode == "udp", "Invalid transport")
            transport = ["udp4", "-p", "20888"]
            probe_arg = "udp"
            inherited = ()
        client = subprocess.Popen([probe_exe, probe_arg], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  pass_fds=inherited, bufsize=0, env=dict(os.environ, FASTBEE_XRCE_PRIVATE="1"))
        stack.callback(client.stdout.close)
        stack.callback(client.stdin.close)
        stack.callback(reap, client)
        for generation, values in enumerate(([-1001, -1002, -1003], [2001, 2002, 2003]), start=1):
            log = stack.enter_context(open(f"agent-{generation}.log", "xb"))
            # Level 5 records DDS writes separately from XRCE acknowledgements.
            agent = subprocess.Popen([agent_exe, *transport, "-v", "5"], stdout=log, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, start_new_session=True)
            stack.callback(reap, agent)
            time.sleep(0.4)
            require(agent.poll() is None, "Agent startup failed")
            command(client, "CONNECT", "OPEN " + str(generation), timeout=18)
            data["sessions"].append(generation)
            publishers(1)
            for value in values:
                command(client, "WRITE", "ACK " + str(value))
                data["acknowledged"].append(value)
                wait_until(lambda: data["observed"] == data["acknowledged"], 4, "Sample was not delivered")
            if generation == 1:
                stop_agent(agent, data)
                command(client, "PROBE_DOWN", "LOST")
                data["lost"] = True
                publishers(0)
            else:
                command(client, "CLOSE", "CLOSED")
                data["clientExit"] = client.wait(timeout=4)
                publishers(0)  # Require removal by XRCE DELETE while this Agent is alive.
                stop_agent(agent, data)
    data["cleanup"] = True


def main():
    mode, agent, client, *parents = sys.argv[1:]
    isolate(parents)
    evidence = {"mode": mode, "domain": 20, "topic": TOPIC, "acknowledged": [], "observed": [],
                "sessions": [], "publishers": [], "agentExit": [], "lost": False, "cleanup": False}
    try:
        observe(mode, agent, client, evidence)
    finally:
        Path("observation.json").write_text(json.dumps(evidence, indent=2) + "\n", "utf-8")


if __name__ == "__main__":
    main()
