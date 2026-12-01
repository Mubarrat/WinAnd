import ctypes
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import sys
import tempfile


def receive(stream):
    header = stream.readline()
    assert header.startswith(b"Content-Length: "), header
    length = int(header.split(b":", 1)[1])
    assert stream.readline() == b"\r\n"
    message = stream.read(length)
    assert len(message) == length
    return json.loads(message)


def serve_jdwp(listener, interactive=False):
    with listener.accept()[0] as peer, peer.makefile("rb") as stream:
        peer.settimeout(4)
        handshake = b"JDWP-Handshake"
        assert stream.read(len(handshake)) == handshake
        peer.sendall(handshake)
        assert stream.read(11) == struct.pack(">IIBBB", 11, 1, 0, 1, 1)

        def jdwp_string(value):
            return struct.pack(">I", len(value)) + value

        payload = (jdwp_string(b"Fixture debugger") + struct.pack(">II", 1, 8)
                   + jdwp_string(b"17") + jdwp_string(b"Fixture VM"))
        peer.sendall(struct.pack(">IIBH", 11 + len(payload), 1, 128, 0) + payload)
        if interactive:
            sizes = struct.pack(">IIIII", 8, 8, 8, 8, 8)
            frames = struct.pack(">IQBQQQ", 1, 0x42, 1, 0x11, 0x22, 0x33)
            requests = [
                (1, 8, b"", b""),
                (1, 7, b"", sizes),
                (1, 4, b"", struct.pack(">IQ", 1, 0x123)),
                (1, 7, b"", sizes),
                (11, 6, struct.pack(">QII", 0x123, 0, 0xffffffff), frames),
                (1, 9, b"", b""),
            ]
            for packet_id, (command_set, command, args, reply) in enumerate(requests, 2):
                assert stream.read(11) == struct.pack(">IIBBB", 11 + len(args), packet_id, 0, command_set, command)
                assert stream.read(len(args)) == args
                peer.sendall(struct.pack(">IIBH", 11 + len(reply), packet_id, 128, 0) + reply)



def run(adapter, program, expected_event=None, transport=None):
    stop = expected_event == "--stop"
    native = stop or expected_event == "--native"
    if native:
        expected_event = None
    tcp = transport == "--tcp"
    command_line = [adapter, "--tcp", "0"] if tcp else [adapter]
    with ExitStack() as resources:
        process = resources.enter_context(subprocess.Popen(command_line, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE if tcp else None, env=os.environ))
        try:
            reader, writer = process.stdout, process.stdin
            if tcp:
                banner = process.stderr.readline().decode().strip()
                assert banner.startswith("DAP listening on 127.0.0.1:"), banner
                peer = resources.enter_context(socket.create_connection(("127.0.0.1", int(banner.rsplit(":", 1)[1])), 5))
                reader = writer = resources.enter_context(peer.makefile("rwb"))
            seq = 0

            def send(command, **arguments):
                nonlocal seq
                seq += 1
                body = json.dumps(dict(seq=seq, type="request", command=command, arguments=arguments)).encode()
                header = f"Content-Length: {len(body)}\r\n\r\n".encode()
                writer.write(header + body)
                writer.flush()
                reply = receive(reader)
                assert reply["type"] == "response" and reply["request_seq"] == seq and reply["success"], reply
                return reply

            send("initialize")
            assert receive(reader)["event"] == "initialized"
            if Path(program).stem == "winand_devtools_diagnostic_fixture":
                with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
                    listener.bind(("127.0.0.1", 0))
                    listener.listen()
                    listener.settimeout(4)
                    serving = executor.submit(serve_jdwp, listener)
                    version = send("winand/jdwpVersion", port=listener.getsockname()[1])["body"]
                    serving.result(timeout=5)
                    assert version == dict(description="Fixture debugger", jdwpMajor=1, jdwpMinor=8,
                                           vmVersion="17", vmName="Fixture VM")
            if native:
                with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
                    listener.bind(("127.0.0.1", 0))
                    listener.listen()
                    listener.settimeout(4)
                    serving = executor.submit(serve_jdwp, listener, True)
                    assert send("winand/attachJava", port=listener.getsockname()[1])["body"]["jdwpMajor"] == 1
                    assert send("winand/suspendJava")["body"]["suspended"] is True
                    threads = send("winand/javaThreads")["body"]["threads"]
                    assert threads == [{"id": "0x123"}]
                    frames = send("winand/javaStack", threadId=threads[0]["id"])["body"]["frames"]
                    assert frames == [dict(id="0x42", typeTag=1, typeId="0x11", methodId="0x22", codeIndex="0x33")]
                    assert send("winand/resumeJava")["body"]["suspended"] is False
                    serving.result(timeout=5)
            if native and not stop:
                source = Path(__file__).resolve().with_name("diagnostic_fixture.cpp")
                line = next(number for number, text in enumerate(source.read_text().splitlines(), 1)
                            if 'std::fputs("Launching diagnostic fixture' in text)
                initial_bp = send("setBreakpoints", source={"path": str(source)}, breakpoints=[{"line": line}])
                assert initial_bp["body"]["breakpoints"][0]["verified"] is False
            launch = send("launch", program=program, noDebug=not native)
            started = receive(reader)
            assert started["event"] == "process"
            assert started["body"]["systemProcessId"] == launch["body"]["pid"]

            output = []
            if native:
                if not stop:
                    resolved = receive(reader)
                    assert resolved["event"] == "breakpoint" and resolved["body"]["breakpoint"]["verified"], resolved
                stopped = receive(reader)
                assert stopped["event"] == "stopped" and stopped["body"]["reason"] == "entry"
                thread = stopped["body"]["threadId"]
                if stop:
                    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                    kernel.OpenProcess.argtypes = [ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
                    kernel.OpenProcess.restype = ctypes.c_void_p
                    kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
                    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
                    target = kernel.OpenProcess(0x100000, False, launch["body"]["pid"])
                    assert target
                    try:
                        if tcp:
                            send("terminate")
                            while True:
                                stopped_event = receive(reader)
                                if stopped_event["event"] == "terminated":
                                    break
                        send("disconnect")
                        assert kernel.WaitForSingleObject(target, 5000) == 0
                        assert process.wait(timeout=5) == 0
                    finally:
                        kernel.CloseHandle(target)
                    return
                assert send("threads")["body"]["threads"][0]["id"] == thread
                first = send("stackTrace", threadId=thread)["body"]["stackFrames"]
                assert first and first[0]["instructionPointerReference"].startswith("0x")
                scope = send("scopes", frameId=first[0]["id"])["body"]["scopes"][0]
                registers = send("variables", variablesReference=scope["variablesReference"])["body"]["variables"]
                rip = next(item["value"] for item in registers if item["name"] == "rip")
                assert rip == first[0]["instructionPointerReference"]
                assert send("evaluate", frameId=first[0]["id"], expression="$rip")["body"]["result"] == rip
                if "WINAND_LLVM_DISASSEMBLER" in os.environ or Path(adapter).with_name("LLVM-C.dll").is_file():
                    reference = first[0]["instructionPointerReference"]
                    decoded = send("disassemble", memoryReference=reference, instructionCount=3)["body"]["instructions"]
                    assert len(decoded) == 3 and decoded[0]["address"] == reference
                    assert all(item["instruction"] != "<unavailable>" for item in decoded)
                send("next", threadId=thread, granularity="instruction")
                stepped = receive(reader)
                assert stepped["event"] == "stopped" and stepped["body"]["reason"] == "step"
                assert stepped["body"]["threadId"] == thread
                second = send("stackTrace", threadId=thread)["body"]["stackFrames"]
                assert first[0]["instructionPointerReference"] != second[0]["instructionPointerReference"]
                address = second[0]["instructionPointerReference"]
                result = send("setInstructionBreakpoints", breakpoints=[{"instructionReference": address}])
                assert result["body"]["breakpoints"][0]["verified"]
                assert send("continue", threadId=thread)["body"]["allThreadsContinued"]
                breakpoint = receive(reader)
                assert breakpoint["event"] == "stopped"
                assert breakpoint["body"]["reason"] == "instruction breakpoint"
                assert send("stackTrace", threadId=thread)["body"]["stackFrames"][0]["instructionPointerReference"] == address
                assert not send("setInstructionBreakpoints", breakpoints=[])["body"]["breakpoints"]
                source = Path(__file__).resolve().with_name("diagnostic_fixture.cpp")
                line = next(number for number, text in enumerate(source.read_text().splitlines(), 1)
                            if 'std::fputs("Launching diagnostic fixture' in text)
                args = dict(source={"path": str(source)}, breakpoints=[{"line": line}])
                resolved = send("setBreakpoints", **args)["body"]["breakpoints"]
                assert resolved[0]["verified"], resolved
                send("continue", threadId=thread)
                hit = receive(reader)
                while hit["event"] == "output":
                    output.append(hit["body"]["output"])
                    hit = receive(reader)
                assert hit["event"] == "stopped" and hit["body"]["reason"] == "breakpoint", hit
                assert not send("setBreakpoints", source=args["source"], breakpoints=[])["body"]["breakpoints"]
                assert send("continue", threadId=thread)["body"]["allThreadsContinued"]

            exit_code = None
            while True:
                event = receive(reader)
                name = event["event"]
                if name == "output":
                    assert exit_code is None
                    output.append(event["body"]["output"])
                elif name == "exited":
                    assert exit_code is None
                    exit_code = event["body"]["exitCode"]
                elif name == "terminated":
                    break
                else:
                    raise AssertionError(event)
            assert exit_code is not None
            assert "".join(output).strip()
            if Path(program).stem == "winand_devtools_diagnostic_fixture":
                assert exit_code == 23
                assert "".join(output) == ("Launching diagnostic fixture\r\nDiagnostic fixture completed.\r\n"
                                           "[WinAnd fixture] Fixture completed\r\n")
            session = send("winand/readSessionEvents")["body"]
            assert session["running"] is False and session["exitCode"] == exit_code
            assert not session["truncated"]
            events = session["events"]
            assert [e["sequence"] for e in events] == list(range(1, len(events) + 1))
            for event in events:
                assert event["protocolVersion"] == 1
                assert event["sessionId"] == session["sessionId"]
                assert event["processId"] == launch["body"]["pid"]
                assert event["threadId"] > 0
                assert event["timestamp"].endswith("Z")
            assert not send("winand/readSessionEvents", offset=session["nextOffset"])["body"]["events"]
            failure = next((e for e in events if e["severity"] == "error"), None)
            assert session["firstFailure"] == failure
            with tempfile.TemporaryDirectory() as directory:
                capture_path = Path(directory) / "launch.json"
                export = send("winand/exportSession", path=str(capture_path))["body"]
                capture = json.loads(capture_path.read_text(encoding="utf-8"))
                assert export["sessionId"] == capture["sessionId"] == session["sessionId"]
                assert capture["protocolVersion"] == 1 and capture["firstFailure"] == failure
                assert capture["events"] == events and capture["exitCode"] == exit_code

            if Path(program).stem == "winand_devtools_diagnostic_fixture":
                assert [event["event"] for event in events] == ["fixture.completed"]
            else:
                print(json.dumps(session, indent=2))
                assert events, "No structured runtime events were captured"
                assert any(event["severity"] == "error" for event in events), session
            if expected_event:
                assert any(event["event"] == expected_event for event in events), session
            send("disconnect")
            assert process.wait(timeout=5) == 0
            if tcp:
                assert not process.stdout.read()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    run(*sys.argv[1:])
