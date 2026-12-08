#!/usr/bin/env python3
"""Compare repeatability offline. Never opens USB, alters templates or exports images.

Requires an analysis-only shared build of unchanged elanpress-match.c and
elanpress-sift.c at work/elanpress-offline.so, plus GLib, numpy and cv2 bindings.
"""
import argparse
import ctypes as C
import hashlib
import json
import math
import os
from pathlib import Path

import cv2
from gi.repository import GLib
import numpy as np

ROOT = Path(__file__).resolve().parents[1]


class Keypoint(C.Structure):
    _fields_ = [(n, C.c_float) for n in ('x', 'y', 'angle', 'scale', 'response')] + [('desc', C.c_uint8 * 128)]


class Features(C.Structure):
    _fields_ = [('kp', C.POINTER(Keypoint)), ('n', C.c_uint)]


def load_images(path):
    original = path.read_bytes()
    storage = GLib.Variant.new_from_bytes(GLib.VariantType.new('a{sv}'), GLib.Bytes.new(original), False)
    if not storage.is_normal_form() or storage.n_children() != 1:
        raise ValueError('Expected one normal-form example print')
    value = storage.get_child_value(0).get_child_value(1).get_variant()
    if value.get_type_string() != 'ay':
        raise ValueError('Expected serialized print bytes')
    serialized = bytes(value.unpack())
    if serialized[:3] != b'FP3':
        raise ValueError('Expected FP3 header')
    # Exact format from this fork's fp-print.c; no names/metadata are exported.
    print_v = GLib.Variant.new_from_bytes(GLib.VariantType.new('(issbymsmsia{sv}v)'),
                                         GLib.Bytes.new(serialized[3:]), False)
    if not print_v.is_normal_form() or print_v.get_child_value(1).unpack() != 'elanpress':
        raise ValueError('Invalid or incompatible print')
    data = print_v.get_child_value(9)
    while data.get_type_string() == 'v':
        data = data.get_variant()
    if data.get_type_string() != '(qqqaay)':
        raise ValueError('Unexpected elanpress payload')
    version, width, height, images = data.unpack()
    if version != 1 or not width or not height or not images:
        raise ValueError('Unexpected print version/dimensions')
    images = [np.frombuffer(bytes(img), dtype=np.uint8).reshape(height, width).copy() for img in images]
    return original, images


class Matcher:
    def __init__(self):
        self.lib = C.CDLL(str(ROOT / 'work/elanpress-offline.so'))
        self.lib.elanpress_image_features.argtypes = [C.POINTER(C.c_uint8), C.c_int, C.c_int]
        self.lib.elanpress_image_features.restype = C.POINTER(Features)
        self.lib.elanpress_match_features.argtypes = [C.POINTER(Features)] * 2
        self.lib.elanpress_match_features.restype = C.c_uint
        self.lib.elanpress_features_free.argtypes = [C.POINTER(Features)]
        self.lib.elanpress_features_free.restype = None
        self.sift = cv2.SIFT_create(nfeatures=300)

    def extract(self, image, implementation):
        image = np.ascontiguousarray(image)
        if implementation == 'elanpress':
            f = self.lib.elanpress_image_features(image.ctypes.data_as(C.POINTER(C.c_uint8)),
                                                 image.shape[1], image.shape[0])
            return f, None
        kp, desc = self.sift.detectAndCompute(image, None)
        array = (Keypoint * len(kp))()
        if desc is not None:
            for i, (k, d) in enumerate(zip(kp, desc)):
                array[i].x, array[i].y = k.pt
                array[i].angle = k.angle * math.pi / 180
                array[i].scale = k.size / 2
                array[i].response = k.response
                array[i].desc[:] = np.clip(np.rint(d), 0, 255).astype(np.uint8)
        f = Features(array, len(kp))
        return C.pointer(f), (f, array)

    def free(self, item):
        f, owned = item
        if owned is None:
            self.lib.elanpress_features_free(f)

    def score(self, a, b):
        return self.lib.elanpress_match_features(a[0], b[0])


def summary(values):
    a = np.array(values)
    return dict(min=int(a.min()), median=float(np.median(a)), max=int(a.max()),
                at_least_12=int(np.count_nonzero(a >= 12)), count=len(values))


def independent_opencv(images):
    sift = cv2.SIFT_create(nfeatures=300)
    features = [sift.detectAndCompute(im, None) for im in images]
    bf = cv2.BFMatcher(cv2.NORM_L2)
    candidates, aligned = [], []
    cv2.setRNGSeed(0)
    for i, (ak, ad) in enumerate(features):
        for j, (bk, bd) in enumerate(features):
            if i == j:
                continue
            good = [] if ad is None or bd is None or len(bd) < 2 else [
                pair[0] for pair in bf.knnMatch(ad, bd, k=2)
                if len(pair) == 2 and pair[0].distance < 0.8 * pair[1].distance]
            candidates.append(len(good))
            distinct = 0
            if len(good) >= 3:
                a = np.float32([ak[k.queryIdx].pt for k in good])
                b = np.float32([bk[k.trainIdx].pt for k in good])
                matrix, mask = cv2.estimateAffinePartial2D(a, b, method=cv2.RANSAC,
                                                          ransacReprojThreshold=3)
                if matrix is not None:
                    distinct = len({k.trainIdx for k, ok in zip(good, mask.ravel()) if ok})
            aligned.append(distinct)
    return dict(candidates=summary(candidates), distinct_inliers=summary(aligned),
                note='Independent diagnostic similarity fit; not a deployed or security-calibrated matcher.')



def analyze(images):
    cv2.setNumThreads(1)
    m = Matcher()
    result = dict(images=len(images), dimensions=list(images[0].shape[::-1]), threshold=12,
                  note='Dependent enrolled-image comparisons, not independent verification trials; no impostor data.')
    for implementation in ('elanpress', 'opencv'):
        extracted = [m.extract(im, implementation) for im in images]
        try:
            matrix = [[m.score(a, b) for b in extracted] for a in extracted]
            translations = {}
            for dx, dy in ((1, 0), (3, 0), (0, 1), (0, 3), (5, 3)):
                scores = []
                for image, original in zip(images, extracted):
                    shifted = cv2.warpAffine(image, np.float32([[1, 0, dx], [0, 1, dy]]),
                                            (image.shape[1], image.shape[0]), borderMode=cv2.BORDER_REFLECT_101)
                    f = m.extract(shifted, implementation)
                    try:
                        scores.append(m.score(f, original))
                    finally:
                        m.free(f)
                translations[f'{dx},{dy}'] = dict(summary(scores), scores=scores)
            result[implementation] = dict(keypoints=[int(f[0].contents.n) for f in extracted],
                self_scores=[matrix[i][i] for i in range(len(images))],
                pairwise=matrix, off_diagonal=summary([matrix[i][j] for i in range(len(images))
                                                      for j in range(len(images)) if i != j]),
                translations=translations)
            rotations = {}
            for angle in (-10, 10):
                scores = []
                for image, original in zip(images, extracted):
                    affine = cv2.getRotationMatrix2D((image.shape[1] / 2, image.shape[0] / 2), angle, 1)
                    changed = cv2.warpAffine(image, affine, (image.shape[1], image.shape[0]),
                                            borderMode=cv2.BORDER_REFLECT_101)
                    f = m.extract(changed, implementation)
                    try:
                        scores.append(m.score(f, original))
                    finally:
                        m.free(f)
                rotations[str(angle)] = dict(summary(scores), scores=scores)
            result[implementation]['rotations'] = rotations
            if implementation == 'opencv':
                variants = {
                    'clahe': lambda im: cv2.createCLAHE(clipLimit=2, tileGridSize=(6, 2)).apply(im),
                    'highpass': lambda im: np.clip(128 + 3 * (im.astype(np.float32) -
                        cv2.GaussianBlur(im.astype(np.float32), (0, 0), 3)), 0, 255).astype(np.uint8),
                    'blur': lambda im: cv2.GaussianBlur(im, (0, 0), 0.7),
                }
                preprocessing = {}
                for name, transform in variants.items():
                    variant = [m.extract(transform(im), 'opencv') for im in images]
                    values = [m.score(a, b) for i, a in enumerate(variant)
                              for j, b in enumerate(variant) if i != j]
                    preprocessing[name] = summary(values)
                inverted = [m.extract(255 - im, 'opencv') for im in images]
                preprocessing['probe-polarity-inverted'] = summary([
                    m.score(a, b) for i, a in enumerate(inverted)
                    for j, b in enumerate(extracted) if i != j])
                result['diagnostic_preprocessing'] = preprocessing
        finally:
            for f in extracted:
                m.free(f)
    result['opencv_independent_bf_affine'] = independent_opencv(images)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--storage', type=Path, default=ROOT / 'private/elanpress/test-storage.variant')
    args = p.parse_args()
    os.umask(0o077)
    original, images = load_images(args.storage)
    result = analyze(images)
    if hashlib.sha256(args.storage.read_bytes()).digest() != hashlib.sha256(original).digest():
        raise RuntimeError('Template changed during diagnostic')
    result['original_template_unchanged'] = True
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
