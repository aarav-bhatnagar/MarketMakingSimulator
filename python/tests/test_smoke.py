def test_imports():
    import lightgbm
    import numpy
    import polars

    import mmml

    assert mmml.__version__
    assert lightgbm.__version__ and numpy.__version__ and polars.__version__
