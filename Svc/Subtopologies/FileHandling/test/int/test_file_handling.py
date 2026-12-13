"""test_file_handling.py:

Test the file handling functionality with:
1. Uplink a file
2. Downlink a file

Files are written on the flight side under the directory named by the "flightDirectory" key of the
deployment configuration (default "/tmp"), so deployments that restrict file access can point the
tests at a directory they allow.
"""

import tempfile
from pathlib import Path
import random


def _flight_path(fprime_test_api, name):
    config = fprime_test_api.load_config_file() or {}
    return f"{config.get('flightDirectory', '/tmp')}/{name}"


def _uplink(fprime_test_api, data, flight_path):
    with tempfile.NamedTemporaryFile(mode="w+") as tmp_file_in:
        tmp_file_in.write(data)
        tmp_file_in.flush()
        # Begin file uplink and wait for completion event
        fprime_test_api.uplink_file_and_await_completion(
            tmp_file_in.name, destination=flight_path, timeout=15
        )


def _remove(fprime_test_api, flight_path):
    fprime_test_api.send_and_assert_command(
        f"{fprime_test_api.get_mnemonic('Svc.FileManager')}.RemoveFile",
        [flight_path, True],
        max_delay=5,
    )


def test_uplink_file(fprime_test_api):
    """Create a file locally, uplink it, and verify that FSW reports the expected file size."""

    TEST_DATA = f"test uplink data {random.random()}\n"
    # Short random name to avoid collisions and filename length limits
    flight_path = _flight_path(fprime_test_api, f"ul_{random.randint(0, 10000)}.txt")

    _uplink(fprime_test_api, TEST_DATA, flight_path)
    try:
        file_manager = fprime_test_api.get_mnemonic("Svc.FileManager")
        fprime_test_api.send_and_assert_command(
            f"{file_manager}.FileSize",
            [flight_path],
            max_delay=5,
            events=[
                fprime_test_api.get_event_pred(
                    f"{file_manager}.FileSizeSucceeded", [flight_path, len(TEST_DATA)]
                )
            ],
        )
    finally:
        _remove(fprime_test_api, flight_path)


def test_downlink_file(fprime_test_api):
    """Uplink a file, downlink it under another name, and verify the contents are unchanged."""
    TEST_DATA = f"test downlink data {random.random()}\n"

    # Retrieve GDS sandbox area for file downlink
    down_store = Path(fprime_test_api.pipeline.down_store)
    if not down_store.exists():
        down_store.mkdir(parents=True, exist_ok=True)

    # Add some randomness to avoid collisions in the downlink folder
    output_filename = f"downlink_test_{random.randint(0, 10000)}.txt"
    output_file = down_store / output_filename
    flight_path = _flight_path(fprime_test_api, f"dl_{random.randint(0, 10000)}.txt")

    _uplink(fprime_test_api, TEST_DATA, flight_path)
    try:
        # Request file downlink via FSW command
        fprime_test_api.send_and_assert_command(
            f"{fprime_test_api.get_mnemonic('Svc.FileDownlink')}.SendFile",
            [flight_path, str(output_filename)],
        )
        assert output_file.read_text() == TEST_DATA
    finally:
        _remove(fprime_test_api, flight_path)
