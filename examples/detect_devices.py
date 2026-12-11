#!/usr/bin/env python3
"""Classify LAN devices as slave, master, or not connected."""

import platform
import socket
import subprocess

DEVICES = [
    "192.168.85.200",
    "192.168.85.201",
    "192.168.85.202",
    "192.168.85.203",
]

DISCOVERY_PORT = 4952
REQUEST = b"IR3DS_DISCOVER_V1"
RESPONSE = b"IR3DS_CLIENT_V1"
PING_TIMEOUT_MS = 1000
UDP_TIMEOUT_SECONDS = 1.0


def ping(ip: str) -> bool:
    """Return True only when the system ping command receives an echo reply."""
    system = platform.system().lower()
    if system == "windows":
        command = ["ping", "-n", "1", "-w", str(PING_TIMEOUT_MS), ip]
    else:
        # -W is seconds on Linux and commonly accepted by macOS as well.
        command = ["ping", "-c", "1", "-W", "1", ip]

    try:
        result = subprocess.run(
            command,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=3,
            check=False,
        )
        return result.returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


def is_input_redirection_client(ip: str) -> bool:
    """Ask the 3DS discovery endpoint. False means no valid app response."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.settimeout(UDP_TIMEOUT_SECONDS)
            sock.sendto(REQUEST, (ip, DISCOVERY_PORT))
            response, _peer = sock.recvfrom(128)
            return response == RESPONSE
    except (OSError, socket.timeout):
        return False


def classify(ip: str) -> str:
    if not ping(ip):
        return "not connected"
    if is_input_redirection_client(ip):
        return "slave"
    return "master"


if __name__ == "__main__":
    for address in DEVICES:
        print(f"{address}: {classify(address)}")
