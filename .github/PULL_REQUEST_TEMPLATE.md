## Summary
- What problem does this PR solve?
- Scope and non-goals:

## Verification Checklist
- [ ] `./tools/bk test` passed (Python tool tests + Host CTest with ASan/UBSan)
- [ ] `./tools/bk doctor` passed for affected profiles
- [ ] `python3 tools/check_architecture_doc.py` passed (if examples/ports/docs changed)
- [ ] Target Docker firmware build verified (specify `--board` / `--example` or `--profile`, or note why skipped)
- [ ] Hardware UART / functional verification (specify board & observed result, or state "Not hardware-tested")

## Risk & Compatibility Notes
- Any config/Kconfig/SDK patch changes?
- Remaining limitations or follow-ups:
