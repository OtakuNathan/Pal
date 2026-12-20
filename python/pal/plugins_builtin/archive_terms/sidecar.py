"""Dictionary-backed lexical batches, isolated from Resident and other providers."""
from pal.plugins.sidecar import Plugin, rpc


class Terms(Plugin):
    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Tokenize:
            from pal.shared.text_search import archive_terms_facet

            return archive_terms_facet(body.decode()).encode()
        return await super().operate(method, body)


if __name__ == "__main__":
    Terms("archive_terms").run()
