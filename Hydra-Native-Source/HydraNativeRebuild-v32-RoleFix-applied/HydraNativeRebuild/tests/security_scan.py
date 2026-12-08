#!/usr/bin/env python3
"""Offline heuristic security scan for Hydra source files.

This is a triage tool, not a malware verdict. Every finding requires manual review.
Uses only the Python standard library and never accesses the network.
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".cs", ".ps1", ".bat", ".cmd"}
RULES = {
    "network_client": re.compile(
        r"\b(WSAStartup|WinHttpOpen|WinHttpConnect|InternetOpen|URLDownloadToFile|"
        r"curl_easy_perform|http[s]?://)\b", re.IGNORECASE
    ),
    "process_execution": re.compile(
        r"\b(CreateProcess(?:A|W)?|ShellExecute(?:A|W)?|WinExec|system|popen)\s*\(",
        re.IGNORECASE
    ),
    "remote_process_memory": re.compile(
        r"\b(OpenProcess|VirtualAllocEx|WriteProcessMemory|CreateRemoteThread|"
        r"QueueUserAPC|NtWriteVirtualMemory)\b", re.IGNORECASE
    ),
    "persistence": re.compile(
        r"\b(RegSetValue(?:Ex)?[AW]?|CreateService[AW]?|ChangeServiceConfig[AW]?)\b|"
        r"CurrentVersion\\Run", re.IGNORECASE
    ),
    "credential_access": re.compile(
        r"\b(CredRead[AW]?|CryptUnprotectData|LsaRetrievePrivateData|"
        r"GetCredential|LogonUser[AW]?)\b", re.IGNORECASE
    ),
    "dynamic_loading": re.compile(
        r"\b(LoadLibrary[AW]?|GetProcAddress)\s*\(", re.IGNORECASE
    ),
    "keyboard_capture": re.compile(
        r"\b(SetWindowsHookEx[AW]?|GetAsyncKeyState|GetKeyState|GetKeyboardState)\s*\(",
        re.IGNORECASE
    ),
    "memory_protection": re.compile(
        r"\b(VirtualAlloc|VirtualProtect|NtProtectVirtualMemory)\s*\(", re.IGNORECASE
    ),
}

DEFAULT_IGNORES = {".git", ".vs", "Debug", "Release", "x64", "x86", "build", "out"}


def scan(root: pathlib.Path, ignores: set[str]) -> int:
    findings = 0
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in SOURCE_SUFFIXES:
            continue
        if any(part in ignores for part in path.parts):
            continue
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError as exc:
            print(f"READ_ERROR {path}: {exc}")
            continue
        for number, line in enumerate(lines, 1):
            stripped = line.strip()
            if not stripped or stripped.startswith(("//", "/*", "*", "#")):
                continue
            for category, pattern in RULES.items():
                if pattern.search(line):
                    findings += 1
                    print(f"{category}\t{path}:{number}\t{stripped[:220]}")
    print(f"\nScanned source tree: {root}")
    print(f"Heuristic findings: {findings}")
    print("Review every finding manually; API names alone do not establish malicious behavior.")
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", default=".", help="source tree to scan")
    parser.add_argument("--include-build", action="store_true", help="scan common build/output folders too")
    args = parser.parse_args()
    ignored = set() if args.include_build else set(DEFAULT_IGNORES)
    root = pathlib.Path(args.root).resolve()
    if not root.is_dir():
        print(f"Not a directory: {root}", file=sys.stderr)
        return 2
    scan(root, ignored)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
