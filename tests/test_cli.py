"""Argument validation before any hardware is opened (full Linux build only)."""
from pathlib import Path
import subprocess
import unittest


@unittest.skipUnless((Path(__file__).resolve().parents[1] / 'dcc').is_file(),
                     'requires the Linux application build')
class CliTests(unittest.TestCase):
    def run_invalid(self, *options):
        binary = Path(__file__).resolve().parents[1] / 'dcc'
        result = subprocess.run([str(binary), 'unused0', 'unused1', *options],
                                capture_output=True, text=True, timeout=3)
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn('[MAIN] Avvio del thread DCC Worker', result.stdout)
        return result.stdout + result.stderr

    def test_net_eirp_requires_opt_in(self):
        self.assertIn('richiede --dcc-net', self.run_invalid('--dcc-net-eirp-offset-db', '1'))

    def test_invalid_net_eirp(self):
        for value in ('nan', 'inf', '32', '-32', '1x'):
            with self.subTest(value=value):
                self.assertIn('Offset EIRP non valido', self.run_invalid('--dcc-net', '--dcc-net-eirp-offset-db', value))
        self.assertIn('Valore mancante', self.run_invalid('--dcc-net', '--dcc-net-eirp-offset-db'))

    def test_existing_option_constraints_with_net(self):
        self.assertIn('solo in modalità reattiva', self.run_invalid('--dcc-net', '--limeric', '--fake-cbr'))
        self.assertIn('richiede --cam-static', self.run_invalid('--dcc-net', '--cam-force-100ms'))

    def test_cbr_source_validation(self):
        self.assertIn('Valore mancante per --cbr-source', self.run_invalid('--cbr-source'))
        for value in ('foo', 'HTT', ''):
            with self.subTest(value=value):
                self.assertIn('Valore non valido per --cbr-source', self.run_invalid('--cbr-source', value))
        self.assertIn('specificato più volte', self.run_invalid('--cbr-source', 'htt', '--cbr-source', 'survey'))
        self.assertIn('richiede --cbr-source htt', self.run_invalid('--htt-debugfs-path', '/tmp'))
        self.assertIn('richiede --cbr-source htt',
                      self.run_invalid('--cbr-source', 'survey', '--htt-debugfs-path', '/tmp'))
        self.assertIn('Percorso mancante', self.run_invalid('--cbr-source', 'htt', '--htt-debugfs-path'))

    def test_cam_tx_ocb_validation(self):
        self.assertIn('richiede --cam-static', self.run_invalid('--cam-tx-ocb', 'wlan0'))
        self.assertIn('Interfaccia mancante per --cam-tx-ocb', self.run_invalid('--cam-static', '--cam-tx-ocb'))
        self.assertIn('Interfaccia mancante per --cam-tx-ocb',
                      self.run_invalid('--cam-static', '--cam-tx-ocb', '--limeric'))
        self.assertIn('specificato più volte',
                      self.run_invalid('--cam-static', '--cam-tx-ocb', 'a', '--cam-tx-ocb', 'b'))
        self.assertIn('richiede --cam-tx-ocb', self.run_invalid('--cam-static', '--cam-ocb-airtime-rate', '6'))
        for value in ('7', 'x', '', '100'):
            with self.subTest(value=value):
                self.assertIn('Valore non valido per --cam-ocb-airtime-rate',
                              self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-ocb-airtime-rate', value))
        # Absent interface: read-only validation fails before any DCC worker starts.
        self.assertIn('not found', self.run_invalid('--cam-static', '--cam-tx-ocb', 'dcc-test-absent'))

    def test_cam_edca_validation(self):
        self.assertIn('--cam-edca richiede --cam-tx-ocb', self.run_invalid('--cam-static', '--cam-edca', 'vo'))
        for value in ('8', 'VO', 'x', ''):
            with self.subTest(value=value):
                self.assertIn('Valore non valido per --cam-edca',
                              self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-edca', value))
        self.assertIn('Valore mancante per --cam-edca', self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-edca'))
        self.assertIn('specificato più volte',
                      self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-edca', 'vo', '--cam-edca', 'vi'))
        self.assertIn('--cam-edca-vdev richiede --cam-edca',
                      self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-edca-vdev', '0'))
        self.assertIn('Valore fuori intervallo per --cam-edca-vdev',
                      self.run_invalid('--cam-static', '--cam-tx-ocb', 'x', '--cam-edca', 'vo', '--cam-edca-vdev', '256'))

    def test_missing_monitor_placeholder(self):
        binary = Path(__file__).resolve().parents[1] / 'dcc'
        def run(*args):
            result = subprocess.run([str(binary), 'unused0', '-', *args], capture_output=True, text=True, timeout=3)
            self.assertNotEqual(result.returncode, 0)
            return result.stdout + result.stderr
        self.assertIn("'-' non è ammesso", run('--cam-static'))
        self.assertIn("'-' non è ammesso", run('--dcc-net'))
        self.assertIn("'-' non è ammesso", run('--dcc-net', '--cam-static', '--cam-tx-ocb', 'x'))


if __name__ == '__main__':
    unittest.main()
