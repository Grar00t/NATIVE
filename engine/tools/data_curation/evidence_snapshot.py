"""Bind evidence to the bytes read, with bounded memory and change detection.

These are unsigned local file identities, not signatures or writer locks.
Consumers parse ``data``, retain ``identity``, and call ``require_unchanged``
after checking all related evidence. A later consumer must verify the binding
again; this helper cannot prevent a writer changing a file after it returns.
"""
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import stat


_BLOCK = 1024 * 1024
_JSON_LIMIT = 32 * 1024 * 1024


def _fingerprint(value):
    return (value.st_dev, value.st_ino, value.st_mode, value.st_size,
            value.st_mtime_ns, value.st_ctime_ns)


def _cross_api_identity(value):
    # Windows Python 3.12 can expose distinct ctime values through stat/fstat.
    # Keep ctime in the before/after comparisons within each individual API.
    return (value.st_dev, value.st_ino, value.st_mode, value.st_size, value.st_mtime_ns)


@dataclass(frozen=True)
class Snapshot:
    path: Path
    data: bytes | None
    _bytes: int
    _sha256: str
    _stat: tuple
    _requested_path: Path
    _max_bytes: int | None

    @property
    def identity(self):
        """The identity of the original read, never a later re-read."""
        return {"path": str(self.path), "bytes": self._bytes, "sha256": self._sha256}

    @classmethod
    def capture(cls, path, *, max_bytes=None, keep_bytes=False):
        if max_bytes is not None and (type(max_bytes) is not int or max_bytes < 0):
            raise ValueError("Evidence size limit must be a nonnegative integer")
        if keep_bytes and max_bytes is None:
            max_bytes = _JSON_LIMIT
        requested = Path(path).absolute()
        path = requested.resolve(strict=True)
        before = path.stat()
        if not stat.S_ISREG(before.st_mode):
            raise ValueError("Evidence is not a regular file: " + str(path))
        if max_bytes is not None and before.st_size > max_bytes:
            raise ValueError("Oversized evidence: " + str(path))
        digest, count = hashlib.sha256(), 0
        chunks = [] if keep_bytes else None
        # O_NONBLOCK prevents a replacement FIFO from blocking open on POSIX.
        flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NONBLOCK", 0)
        descriptor = os.open(path, flags)
        try:
            with os.fdopen(descriptor, "rb") as stream:
                descriptor = None  # stream owns the descriptor, including on read failure
                opened = os.fstat(stream.fileno())
                if (not stat.S_ISREG(opened.st_mode)
                        or _cross_api_identity(before) != _cross_api_identity(opened)):
                    raise ValueError("Evidence changed before reading: " + str(path))
                while True:
                    raw = stream.read(_BLOCK)
                    if not raw:
                        break
                    count += len(raw)
                    if max_bytes is not None and count > max_bytes:
                        raise ValueError("Oversized evidence: " + str(path))
                    digest.update(raw)
                    if chunks is not None:
                        chunks.append(raw)
                after_fd = os.fstat(stream.fileno())
        finally:
            if descriptor is not None:
                os.close(descriptor)
        after = path.stat()
        if (requested.resolve(strict=True) != path or count != before.st_size
                or _fingerprint(opened) != _fingerprint(after_fd)
                or _fingerprint(before) != _fingerprint(after)):
            raise ValueError("Evidence changed while reading: " + str(path))
        data = b"".join(chunks) if chunks is not None else None
        return cls(path, data, count, digest.hexdigest(), _fingerprint(after),
                   requested, max_bytes)

    def require_unchanged(self):
        """Re-hash even when size and timestamps have not changed."""
        try:
            current = type(self).capture(self._requested_path, max_bytes=self._max_bytes)
        except (OSError, ValueError) as error:
            raise ValueError("Evidence changed during verification: " + str(self.path)) from error
        if (current.path != self.path or current._stat != self._stat
                or current.identity != self.identity):
            raise ValueError("Evidence changed during verification: " + str(self.path))
