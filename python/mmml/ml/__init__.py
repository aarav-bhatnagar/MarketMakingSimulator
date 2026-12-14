"""M7: labels, walk-forward splits, LightGBM / ridge training and .sig output.

Features are computed only in C++ (``featdump``); this package reads the feature files
(``data/features/{SYM}_{YYYYMMDD}.npy`` + ``.json`` sidecar) by column name and never
computes features itself. See SPEC.md sections 6.2, 7, 8 and 9.
"""
