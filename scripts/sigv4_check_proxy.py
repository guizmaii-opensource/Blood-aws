#!/usr/bin/env python3
"""A proxy that checks Signature Version 4 the way AWS does, for the integration run.

moto, the emulator, accepts any signature. This proxy stands in front of it and recomputes the
signature of every request with botocore, the signer of boto3 and the AWS CLI, from what
arrived on the wire: the method, the path, the headers the request says it signed, and the
body. A request whose signature matches is forwarded to the emulator and the answer relayed.
Any other request is answered the way AWS answers it, and never reaches the emulator.

Amazon S3 signs differently, and so does botocore for it: the path is signed as it is sent,
and the SHA-256 of the body travels in a signed header, x-amz-content-sha256. Nothing in
botocore compares that header with the body, so the proxy does, as S3 would.

    sigv4_check_proxy.py --port 5566 --upstream 127.0.0.1:5567 --secret-key testing

Each request is logged to stdout as "signature ok ..." or "signature REFUSED ...".
"""

import argparse
import hashlib
import http.client
import http.server
import json
import re
import sys
import threading
from xml.sax.saxutils import escape

from botocore.auth import S3SigV4Auth, SigV4Auth
from botocore.awsrequest import AWSRequest
from botocore.credentials import Credentials

AUTHORIZATION = re.compile(
    r"^AWS4-HMAC-SHA256 Credential=([^/]+)/(\d{8})/([^/]+)/([^/]+)/aws4_request, "
    r"SignedHeaders=([^,]+), Signature=([0-9a-f]{64})$"
)

# The signing names AWS checks the way it checks Amazon S3.
S3_NAMES = {"s3", "s3express", "s3-outposts", "s3-object-lambda"}

# Not forwarded: they describe one connection, not the message.
HOP_BY_HOP = {"connection", "keep-alive", "transfer-encoding", "content-length", "host"}

LOG_LOCK = threading.Lock()


def log(line):
    with LOG_LOCK:
        print(line, flush=True)


def signing_name(headers):
    """The service the request says it is signed for; empty when it does not say."""
    match = AUTHORIZATION.match(headers.get("authorization", ""))
    return match.group(4) if match else ""


def expected_signature(method, url, headers, body, secret_key, session_token):
    """(wanted, got, detail): the signature botocore computes for this request and the one it
    carries, or (None, None, reason) if the request is malformed."""
    match = AUTHORIZATION.match(headers.get("authorization", ""))
    if not match:
        return None, None, "the Authorization header is not AWS4-HMAC-SHA256"
    access_key, date, region, service, signed_names, signature = match.groups()

    names = signed_names.split(";")
    if names != sorted(names) or "host" not in names or "x-amz-date" not in names:
        return None, None, "SignedHeaders must be sorted and cover host and x-amz-date"
    signed = {}
    for name in names:
        if name not in headers:
            return None, None, f"signed header {name} was not sent"
        signed[name] = headers[name]
    if session_token and signed.get("x-amz-security-token") != session_token:
        return None, None, "the session token is missing, unsigned or wrong"
    timestamp = headers["x-amz-date"]
    if not timestamp.startswith(date):
        return None, None, "x-amz-date and the credential scope disagree"

    # botocore takes a signed x-amz-content-sha256 at its word; AWS does not.
    like_s3 = service in S3_NAMES
    declared = signed.get("x-amz-content-sha256")
    if like_s3 and declared is None:
        return None, None, "x-amz-content-sha256 is missing or not signed"
    if declared is not None and declared != hashlib.sha256(body).hexdigest():
        return None, None, "x-amz-content-sha256 is not the SHA-256 of the body"

    request = AWSRequest(method=method, url=url, data=body, headers=signed)
    request.context["timestamp"] = timestamp
    signer = S3SigV4Auth if like_s3 else SigV4Auth
    auth = signer(Credentials(access_key, secret_key, session_token or None), service, region)
    canonical = auth.canonical_request(request)
    wanted = auth.signature(auth.string_to_sign(request, canonical), request)
    return wanted, signature, f"{service}/{region}"


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):
        pass

    def answer(self, status, headers, body, length=None):
        """Sends a response. `length` is the Content-Length of the answer to a HEAD request,
        which describes a body that is not sent."""
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)) if length is None else length)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def refuse(self, code, s3_code, message):
        log(f"signature REFUSED {self.command} {self.headers.get('x-amz-target', self.path)}: {message}")
        headers = {name.lower(): value for name, value in self.headers.items()}
        if signing_name(headers) in S3_NAMES:
            # Amazon S3 answers in XML.
            body = f"<Error><Code>{s3_code}</Code><Message>{escape(message)}</Message><RequestId>sigv4-check</RequestId></Error>".encode()
            return self.answer(403, [("Content-Type", "application/xml"), ("x-amz-request-id", "sigv4-check")], body)
        body = json.dumps({"__type": code, "message": message}).encode()
        self.answer(403, [("Content-Type", "application/x-amz-json-1.0"), ("x-amzn-RequestId", "sigv4-check")], body)

    def handle_any(self):
        body = self.rfile.read(int(self.headers.get("content-length", "0") or "0"))
        headers = {name.lower(): value for name, value in self.headers.items()}
        url = f"http://{headers.get('host', '')}{self.path}"
        config = self.server.config

        wanted, got, detail = expected_signature(
            self.command, url, headers, body, config.secret_key, config.session_token
        )
        if wanted is None:
            return self.refuse("IncompleteSignatureException", "AuthorizationHeaderMalformed", detail)
        if wanted != got:
            return self.refuse(
                "InvalidSignatureException",
                "SignatureDoesNotMatch",
                "The request signature we calculated does not match the signature you provided.",
            )
        log(f"signature ok {self.command} {headers.get('x-amz-target', self.path)} ({detail})")

        upstream = http.client.HTTPConnection(config.upstream, timeout=30)
        try:
            forwarded = {n: v for n, v in self.headers.items() if n.lower() not in HOP_BY_HOP}
            forwarded["Host"] = headers.get("host", config.upstream)
            upstream.request(self.command, self.path, body=body, headers=forwarded)
            response = upstream.getresponse()
            payload = response.read()
            relayed = [(n, v) for n, v in response.getheaders() if n.lower() not in HOP_BY_HOP]
            length = response.getheader("Content-Length") if self.command == "HEAD" else None
            self.answer(response.status, relayed, payload, length)
        except OSError as error:
            self.answer(502, [("Content-Type", "text/plain")], f"upstream: {error}".encode())
        finally:
            upstream.close()

    do_GET = do_POST = do_PUT = do_DELETE = do_HEAD = do_PATCH = handle_any


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--upstream", required=True, help="host:port of the emulator")
    parser.add_argument("--secret-key", required=True, help="the secret key requests must be signed with")
    parser.add_argument("--session-token", default="", help="when set, requests must sign this token")
    config = parser.parse_args()

    server = http.server.ThreadingHTTPServer(("127.0.0.1", config.port), Handler)
    server.daemon_threads = True
    server.config = config
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
