"""Autenticacao segura com hash scrypt, tokens de sessao e recuperacao de senha."""

from __future__ import annotations

import hashlib
import hmac
import re
import secrets
from typing import Tuple

USERNAME_RE = re.compile(r"^[a-zA-Z0-9_.-]{3,24}$")
DRIVER_NAME_RE = re.compile(r"^.{2,28}$")

SCRYPT_N = 16384
SCRYPT_R = 8
SCRYPT_P = 1
SCRYPT_DKLEN = 32


def hash_secret(plain: str) -> str:
    """Gera hash seguro com salt aleatorio usando scrypt."""
    salt = secrets.token_bytes(16)
    digest = hashlib.scrypt(
        plain.encode("utf-8"),
        salt=salt,
        n=SCRYPT_N,
        r=SCRYPT_R,
        p=SCRYPT_P,
        dklen=SCRYPT_DKLEN,
    )
    return f"scrypt${SCRYPT_N}${SCRYPT_R}${SCRYPT_P}${salt.hex()}${digest.hex()}"


def verify_secret(plain: str, encoded: str) -> bool:
    """Verifica senha ou codigo de recuperacao em tempo constante."""
    try:
        scheme, n_str, r_str, p_str, salt_hex, digest_hex = encoded.split("$")
        if scheme != "scrypt":
            return False
        salt = bytes.fromhex(salt_hex)
        expected = bytes.fromhex(digest_hex)
        computed = hashlib.scrypt(
            plain.encode("utf-8"),
            salt=salt,
            n=int(n_str),
            r=int(r_str),
            p=int(p_str),
            dklen=len(expected),
        )
        return hmac.compare_digest(computed, expected)
    except (ValueError, TypeError):
        return False


def generate_session_token() -> str:
    return secrets.token_hex(32)


def generate_recovery_code() -> str:
    """Gera codigo legivel para recuperacao de senha (ex: GT3-A1B2-C3D4-E5F6)."""
    raw = secrets.token_hex(6).upper()
    return f"GT3-{raw[0:4]}-{raw[4:8]}-{raw[8:12]}"


def validate_registration(username: str, driver_name: str, password: str) -> Tuple[bool, str]:
    clean_user = (username or "").strip()
    clean_driver = (driver_name or "").strip()
    if not USERNAME_RE.match(clean_user):
        return False, "Nome de usuario deve ter de 3 a 24 caracteres (letras, numeros, _, . ou -)."
    if not DRIVER_NAME_RE.match(clean_driver):
        return False, "Nome de piloto deve ter entre 2 e 28 caracteres."
    if not password or len(password) < 6:
        return False, "A senha deve ter pelo menos 6 caracteres."
    return True, ""
