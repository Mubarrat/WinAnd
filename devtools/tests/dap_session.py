import json
import os
from pathlib import Path
import socket
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
import sys


def receive(stream):
    header = stream.readline()
    assert header.startswith(b"Content-Length: "), header
    length = int(header.split(b":", 1)[1])
    assert stream.readline() == b"\r\n"
    message = stream.read(length)
    assert len(message) == length
    return json.loads(message)


def serve_jdwp(listener):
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


def run(adapter, program, expected_event=None):
    env = {key: value for key, value in os.environ.items() if "_PROBE" not in key.upper()
           or not key.upper().startswith("WINAND_")}
    env = {key: value for key, value in env.items() if key.upper() != "WINAND_ANDROID_SO_AUDIT"}
    with subprocess.Popen([adapter], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env) as process:
        try:
            seq = 0

            def send(command, **arguments):
                nonlocal seq
                seq += 1
                body = json.dumps(dict(seq=seq, type="request", command=command, arguments=arguments)).encode()
                header = f"Content-Length: {len(body)}\r\n\r\n".encode()
                process.stdin.write(header + body)
                process.stdin.flush()
                reply = receive(process.stdout)
                assert reply["type"] == "response" and reply["request_seq"] == seq and reply["success"], reply
                return reply

            send("initialize")
            assert receive(process.stdout)["event"] == "initialized"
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
            launch = send("launch", program=program, noDebug=True)
            started = receive(process.stdout)
            assert started["event"] == "process"
            assert started["body"]["systemProcessId"] == launch["body"]["pid"]

            output = []
            exit_code = None
            while True:
                event = receive(process.stdout)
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
                assert "".join(output).split("WINAND_DIAGNOSTIC ", 1)[0] == "Launching diagnostic fixture\r\nDiagnostic fixture completed.\r\n"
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
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    run(*sys.argv[1:])
