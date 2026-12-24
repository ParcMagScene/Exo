              file=sys.stderr, flush=True)

    print(
        f"[tts_server shim] delegation -> {ORPHEUS_SERVER} (venv Orpheus, port {port})",
        flush=True,
    )
    return subprocess.call(
        [str(ORPHEUS_PY), str(ORPHEUS_SERVER)],
        cwd=str(ORPHEUS_DIR),
        env=env,
    )


if __name__ == "__main__":
    raise SystemExit(main())
