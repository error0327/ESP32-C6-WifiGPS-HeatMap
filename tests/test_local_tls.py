"""Run from the repository root using the ESP-IDF Python environment."""

import ipaddress
import ssl
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from cryptography import x509


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "main" / "generate_tls.py"


def generate(path, *, success=True):
    result = subprocess.run(
        [sys.executable, str(SCRIPT), str(path)], capture_output=True, text=True
    )
    if success:
        result.check_returncode()
    else:
        assert result.returncode != 0


class TestLocalTLS(unittest.TestCase):
    def test_build_directories(self):
        with tempfile.TemporaryDirectory(dir=ROOT) as temp:
            first = Path(temp) / "first build"
            second = Path(temp) / "second build"
            generate(first)
            key = (first / "key.pem").read_bytes()
            cert = (first / "cert.pem").read_bytes()
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(first / "cert.pem", first / "key.pem")
            addresses = x509.load_pem_x509_certificate(cert).extensions.get_extension_for_class(
                x509.SubjectAlternativeName
            ).value.get_values_for_type(x509.IPAddress)
            self.assertIn(ipaddress.ip_address("192.168.4.1"), addresses)
            generate(first)
            self.assertEqual(key, (first / "key.pem").read_bytes())
            self.assertEqual(cert, (first / "cert.pem").read_bytes())
            generate(second)
            self.assertNotEqual(key, (second / "key.pem").read_bytes())
            (second / "cert.pem").write_bytes(cert)
            generate(second, success=False)
            (first / "cert.pem").unlink()
            generate(first, success=False)
            self.assertEqual(key, (first / "key.pem").read_bytes())


if __name__ == "__main__":
    unittest.main()
