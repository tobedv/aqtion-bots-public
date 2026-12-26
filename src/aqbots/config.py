"""One config for all tools: config/default.toml < config/local.toml < AQBOTS_SECTION_KEY."""
import os
import tomllib
from pathlib import Path

ROOT = Path(os.environ.get("AQBOTS_ROOT", Path(__file__).resolve().parents[2]))


def load(root: Path = ROOT) -> dict:
    cfg: dict = {}
    for name in ("default.toml", "local.toml"):
        f = root / "config" / name
        if f.exists():
            for section, values in tomllib.loads(f.read_text()).items():
                cfg.setdefault(section, {}).update(values)
    for section, values in cfg.items():
        for key, old in values.items():
            env = os.environ.get(f"AQBOTS_{section}_{key}".upper())
            if env is not None:
                values[key] = type(old)(env)
    return cfg


def path(cfg: dict, section: str, key: str = "dir") -> Path:
    p = Path(cfg[section][key]).expanduser()
    return p if p.is_absolute() else ROOT / p
