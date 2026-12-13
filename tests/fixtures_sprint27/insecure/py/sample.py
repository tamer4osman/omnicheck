# The W3 insecure-API corpus (Python).
import hashlib


def bad_eval(code):
    return eval(code)  # OC018


def bad_digest(data):
    return hashlib.md5(data)  # OC018


def bad_tls(requests, url):
    return requests.get(url, verify=False)  # OC018


def good(requests, url, data):
    myeval(data)                            # neg: identifier boundary
    return requests.get(url, verify=True)   # neg: verification on
