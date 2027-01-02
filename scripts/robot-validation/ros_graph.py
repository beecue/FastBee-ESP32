"""Opt-in ROS 2 Jazzy / Fast DDS graph discovery. No robot commands or actions."""

import argparse
import json
import os
import time

from robot_contract import (ROS_DISTRO, ROS_RMW, Blocked, check_graph_scope, check_snapshot,
                            now_ms, read_json, require, verdict)


def snapshot(observer, graph, sha, compatible, distro, rmw):
    namespace, _, name = graph["node"].rpartition("/")
    namespace = namespace or "/"
    nodes = observer.get_node_names_and_namespaces()
    require(len(nodes) <= 512, "GRAPH_LIMIT")
    count = sum((n, ns) == (name, namespace) for n, ns in nodes)
    require(count == 1, "GRAPH_NODE")
    implicit = {("/parameter_events", "rcl_interfaces/msg/ParameterEvent"),
                ("/rosout", "rcl_interfaces/msg/Log")}
    rules = {(t["direction"], t["topic"]): t["type"] for t in graph["topics"]}
    rows = []
    for direction, query in (("pub", observer.get_publisher_names_and_types_by_node),
                             ("sub", observer.get_subscriber_names_and_types_by_node)):
        topics = query(name, namespace)
        require(len(topics) <= len(rules) + len(implicit), "GRAPH_LIMIT")
        for topic, types in topics:
            require(len(types) == 1, "GRAPH_TYPE")
            if direction == "pub" and (topic, types[0]) in implicit:
                continue
            require(rules.pop((direction, topic), None) == types[0], "GRAPH_TOPIC")
            publishers = observer.get_publishers_info_by_topic(topic)
            subscribers = observer.get_subscriptions_info_by_topic(topic)
            require(len(publishers) <= 1 and len(subscribers) <= 64, "GRAPH_PEERS")
            require(all(e.topic_type == types[0] for e in publishers + subscribers), "GRAPH_TYPE")
            ours = [e for e in (publishers if direction == "pub" else subscribers)
                    if (e.node_name, e.node_namespace) == (name, namespace)]
            require(len(ours) == 1, "GRAPH_ENDPOINT")
            qos = ours[0].qos_profile
            peers = subscribers if direction == "pub" else publishers
            bad = sum(not compatible(qos, p.qos_profile) if direction == "pub"
                      else not compatible(p.qos_profile, qos) for p in peers)
            rows.append(dict(direction=direction, topic=topic, type=types[0],
                             reliability=qos.reliability.name, durability=qos.durability.name,
                             publishers=len(publishers), incompatiblePeers=bad))
    require(not rules, "GRAPH_SIZE")
    return dict(scopeSha256=sha, observedAtMs=now_ms(), domain=observer.context.get_domain_id(),
                observerDistro=distro, observerRmw=rmw,
                node=graph["node"], nodeCount=count, endpoints=sorted(rows, key=lambda row: row["topic"]))


def observe(scope, sha, discovery_seconds):
    distro = os.getenv("ROS_DISTRO")
    require(os.getenv("ROS_VERSION") == "2" and distro == ROS_DISTRO,
            "ROS_JAZZY_REQUIRED")
    require(os.getenv("RMW_IMPLEMENTATION", ROS_RMW) == ROS_RMW, "ROS_FAST_DDS_REQUIRED")
    import rclpy
    rmw = rclpy.get_rmw_implementation_identifier()
    require(rmw == ROS_RMW, "ROS_FAST_DDS_REQUIRED")
    from rclpy.parameter import Parameter
    from rclpy.qos import QoSCompatibility, qos_check_compatible

    def compatible(pub, sub):
        return qos_check_compatible(pub, sub)[0] == QoSCompatibility.OK

    graph = scope["graph"]
    rclpy.init(args=[], domain_id=graph["domain"])
    node = None
    try:
        node = rclpy.create_node(
            "fastbee_graph_observer", use_global_arguments=False, enable_rosout=False,
            start_parameter_services=False,
            parameter_overrides=[Parameter("start_type_description_service", value=False)],
        )
        time.sleep(discovery_seconds)
        first = snapshot(node, graph, sha, compatible, distro, rmw)
        check_snapshot(scope, sha, first, now_ms())
        time.sleep(1)
        second = snapshot(node, graph, sha, compatible, distro, rmw)
        check_snapshot(scope, sha, second, now_ms())
        require(first["observedAtMs"] < second["observedAtMs"]
                and first["endpoints"] == second["endpoints"], "GRAPH_CHANGED")
        return second
    finally:
        if node is not None:
            node.destroy_node()
        rclpy.shutdown()


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--observe", action="store_true", required=True,
                        help="Join the approved ROS domain for discovery only")
    parser.add_argument("scope")
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--discovery-seconds", type=int, choices=range(1, 31), default=5)
    args = parser.parse_args()
    try:
        scope = read_json(args.scope, args.sha256, 65536)
        check_graph_scope(scope, now_ms())
        require(scope["graph"] is not None, "LOCAL_ROS")
        print(json.dumps(observe(scope, args.sha256, args.discovery_seconds)))
        return 0
    except Blocked as exc:
        reason = str(exc)
    except ImportError:
        reason = "ROS_UNAVAILABLE"
    except Exception:
        # DDS and filesystem exceptions can include local paths or peer details.
        reason = "OBSERVATION_FAILED"
    print(json.dumps(verdict(reason)))
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
