import ssl
import unittest
from unittest.mock import patch

from scripts.check_remote_tls import check, firmware_context


class RemoteTlsTest(unittest.TestCase):
    def test_only_firmware_anchor(self):
        context = firmware_context()
        self.assertTrue(context.check_hostname)
        self.assertEqual(context.verify_mode, ssl.CERT_REQUIRED)
        anchor, = context.get_ca_certs()
        self.assertIn((('commonName', 'ISRG Root X1'),), anchor['subject'])

    @patch('scripts.check_remote_tls.socket.create_connection')
    @patch('scripts.check_remote_tls.firmware_context')
    def test_preserves_hostname_and_rejects_bad_certificate(self, context, connect):
        wrap = context.return_value.wrap_socket
        wrap.side_effect = ssl.SSLCertVerificationError()
        with self.assertRaises(ssl.SSLCertVerificationError):
            check('broker.example', 8883)
        wrap.assert_called_once_with(connect.return_value.__enter__.return_value,
                                     server_hostname='broker.example')
        self.assertEqual(connect.call_count, 1)
