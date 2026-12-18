#!/usr/bin/env python3
"""Exercise the search tool over MCP stdio in the bridge's Python environment.

Both peers use the installed MCP SDK. The child intercepts provider HTTPS
requests before any network I/O, and receives only synthetic credentials.
"""
import asyncio
import json
import os
from pathlib import Path
import runpy
import sys
from unittest.mock import patch

SCRIPT = Path(__file__).with_name("xiaozhi_web_search.py")


def child(provider):
    tavily = provider == "tavily"
    host, path = ("api.tavily.com", "/search") if tavily else ("api.firecrawl.dev", "/v2/search")

    class Provider:
        def __init__(self, server, timeout):
            assert (server, timeout) == (host, 8)

        def request(self, method, url, body, headers):
            assert (method, url) == ("POST", path)
            assert headers["Authorization"] == "Bearer fixture"
            data = json.loads(body)
            assert data["max_results" if tavily else "limit"] == 3
            self.query = data["query"]
            self.status = 503 if self.query == "offline" else 200

        def getresponse(self):
            return self

        def read(self, count):
            assert count == 16385
            if self.query == "oversize":
                return b"x" * count
            rows = [{"title": "Fixture", "url": "https://example.com/",
                     "content" if tavily else "description": self.query},
                    {"url": "data:text/plain,skip"}]
            payload = {"results": rows} if tavily else {"data": {"web": rows}}
            return json.dumps(payload).encode()

        def close(self):
            pass

    with patch("http.client.HTTPSConnection", Provider):
        runpy.run_path(str(SCRIPT), run_name="__main__")


async def exercise_provider(provider):
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client

    server = StdioServerParameters(
        command=sys.executable, args=["-B", str(Path(__file__).resolve()), "--fixture", provider],
        env={"PYTHONPATH": os.environ.get("PYTHONPATH", ""),
             "MOSAICO_SEARCH_PROVIDER": provider, provider.upper() + "_API_KEY": "fixture"},
    )
    async with stdio_client(server) as (reader, writer):
        async with ClientSession(reader, writer) as client:
            await client.initialize()
            tools = (await client.list_tools()).tools
            assert len(tools) == 1 and tools[0].name == "web_search"
            assert tools[0].inputSchema["required"] == ["query"]
            reply = await client.call_tool("web_search", {"query": "潮汐"})
            assert not reply.isError
            data = reply.structuredContent or json.loads(reply.content[0].text)
            assert data["sources"] == [{"url": "https://example.com/", "title": "Fixture", "snippet": "潮汐"}]
            for query in ("offline", "oversize", " ", "字" * 134):
                error = await client.call_tool("web_search", {"query": query})
                assert error.isError and "Bearer fixture" not in str(error)
    print(provider, "MCP stdio OK")


async def main():
    for provider in ("tavily", "firecrawl"):
        await asyncio.wait_for(exercise_provider(provider), timeout=30)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--fixture":
        child(sys.argv[2])
    else:
        asyncio.run(main())
