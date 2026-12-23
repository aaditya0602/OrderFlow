import differential_test as diff
import reference_engine as ref


def test_first_difference():
    assert diff.first_difference(b"a\nb\n", b"a\nb\n") is None
    report = diff.first_difference(b"h\nr1\nr2\n", b"h\nr1\nXX\n")
    assert "line 3" in report and "r2" in report and "XX" in report
    assert "line 3" in diff.first_difference(b"h\nr1", b"h\nr1\nr2")
    assert diff.first_difference(b"h\n", b"h\r\n") is not None


def fake_cli(corrupt):
    def runner(cli, book, itch, trace):
        with open(itch, "rb") as stream, open(trace, "w", newline="\n") as out:
            ref.write_trace(stream, out)
        if book == corrupt:
            trace.write_bytes(trace.read_bytes().replace(b",ok,", b",no,", 1))
    return runner


def test_check_passes(tmp_path, capsys):
    assert diff.check("x", 2, 300, 1, tmp_path, fake_cli(corrupt=None))
    assert "seed 2: ok" in capsys.readouterr().out


def test_check_reports_mismatch(tmp_path, capsys):
    assert not diff.check("x", 2, 300, 1, tmp_path, fake_cli(corrupt="fast"))
    assert "book=fast" in capsys.readouterr().out
