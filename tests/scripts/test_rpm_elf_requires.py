from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


CHECKER = Path(__file__).resolve().parents[2] / 'scripts/ci/check-rpm-elf-requires.py'


@unittest.skipUnless(all(shutil.which(tool) for tool in ('rpm', 'rpmbuild', 'rpm2archive', 'readelf')),
                     'requires the Fedora RPM and binutils toolchain')
class RpmElfRequiresTests(unittest.TestCase):
    def test_rejects_an_rpm_that_omits_its_elf_version_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            top = Path(tmp)
            spec = top / 'fixture.spec'
            spec.write_text('''%global debug_package %{nil}
%global __requires_exclude ^libc[.]so[.]6[(]GLIBC_.*
Name: polaris-elf-requires-test
Version: 1
Release: 1
Summary: ELF metadata checker fixture
License: GPL-3.0-or-later
%description
A test payload with the versioned libc capabilities intentionally omitted.
%install
install -Dm0755 /usr/bin/true %{buildroot}/usr/libexec/polaris-elf-requires-test
%files
/usr/libexec/polaris-elf-requires-test
''')
            subprocess.run(['rpmbuild', '-bb', '--define', f'_topdir {top}',
                            '--define', '_smp_build_ncpus 4', spec], check=True,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            package, = (top / 'RPMS').rglob('*.rpm')
            result = subprocess.run([sys.executable, CHECKER, package], text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('polaris-elf-requires-test needs libc.so.6(GLIBC_', result.stdout)


if __name__ == '__main__':
    unittest.main()
