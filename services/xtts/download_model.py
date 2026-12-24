"""Telecharge le modele XTTS-v2 dans le cache HF/Coqui.

Usage (depuis venv XTTS) :
    services/xtts/venv/Scripts/python.exe services/xtts/download_model.py
"""
import os
os.environ.setdefault("COQUI_TOS_AGREED", "1")

from TTS.utils.manage import ModelManager

MODEL = "tts_models/multilingual/multi-dataset/xtts_v2"


def main() -> None:
    mgr = ModelManager()
    model_path, config_path, _ = mgr.download_model(MODEL)
    print(f"OK : {MODEL}")
    print(f"  model_path  = {model_path}")
    print(f"  config_path = {config_path}")


if __name__ == "__main__":
    main()
