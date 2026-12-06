"""Approximate near-duplicate candidates; numeric content is never discarded."""
import hashlib
import re
import struct
from collections import defaultdict

from quality import identity


def sketch(text, limit=256):
    words = re.findall(r"\w+|[^\w\s]", identity(text), flags=re.UNICODE)
    if len(words) < 12:
        return None
    width = 5
    end = len(words) - width + 1
    positions = range(end) if end <= limit else sorted({i * (end - 1) // (limit - 1) for i in range(limit)})
    values = frozenset(int.from_bytes(hashlib.blake2b("\x1f".join(words[i:i + width]).encode(), digest_size=8).digest(), "little") for i in positions)
    numbers = hashlib.sha256("\x1f".join(re.findall(r"\d+(?:[.,]\d+)*", text)).encode()).hexdigest()
    return values, numbers


class NearIndex:
    """32-value MinHash, eight bands, candidate Jaccard >= .90.

    Long records use at most 256 evenly distributed shingles: approximate
    detection only. Different number sequences never cause a near merge.
    """
    def __init__(self):
        self.buckets = defaultdict(list)
        self.items = {}
        self.candidate_limit_hits = 0
        self.comparisons = 0

    def add(self, record_id, text):
        import numpy as np
        item = sketch(text)
        if item is None:
            return []
        values, numbers = item
        array = np.array(sorted(values), dtype=np.uint64)
        offsets = np.array([int.from_bytes(hashlib.sha256(str(i).encode()).digest()[:8], "little") | 1 for i in range(32)], dtype=np.uint64)
        with np.errstate(over="ignore"):
            sig = ((array[:, None] ^ offsets[None, :]) * np.uint64(0x9E3779B185EBCA87)).min(axis=0)
        keys = [(band, sig[band * 4:(band + 1) * 4].tobytes()) for band in range(8)]
        candidates = set()
        for key in keys:
            if len(self.buckets[key]) > 1024:
                self.candidate_limit_hits += 1
            candidates.update(self.buckets[key][:1024])
        matches = []
        for other in sorted(candidates):
            other_values, other_numbers = self.items[other]
            if numbers != other_numbers:
                continue
            self.comparisons += 1
            similarity = len(values & other_values) / len(values | other_values)
            if similarity >= .90:
                matches.append((other, similarity))
        self.items[record_id] = item
        for key in keys:
            self.buckets[key].append(record_id)
        return matches
