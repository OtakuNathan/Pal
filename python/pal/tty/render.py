"""Rich rendering that cooperates with Prompt Toolkit terminal ownership."""

from __future__ import annotations

from io import StringIO
from pathlib import Path
from typing import Any, Callable

from prompt_toolkit.application import get_app_or_none, run_in_terminal
from rich.console import Console
from rich.console import Group
from rich.live import Live
from rich.markdown import Markdown
from rich.text import Text

from pal.channel.tool_echo import BaseToolRenderer, ToolEcho, show_tool_activity
from pal.shared.agent_io import ChannelMessage
from pal.tty.interactions import CONTROL_CARDS, TtyInteraction

_THINKING_PREVIEW_MAX_CHARS = 240


def control_markdown(text: str) -> Markdown:
    """Keep owner-authored card rows separate even inside a Markdown quote."""
    return Markdown("  \n".join(text.splitlines()), hyperlinks=False)


def choice_prompt(interaction: TtyInteraction) -> str:
    """ChoiceInput expects plain text. Keep the rendered prompt inside the transient menu."""
    if not interaction.text.strip():
        return "Choose an action:"
    if interaction.interaction_kind not in CONTROL_CARDS:
        return interaction.text
    output = StringIO()
    Console(file=output, force_terminal=False, color_system=None).print(control_markdown(interaction.text))
    return "\n".join(line.strip() for line in output.getvalue().splitlines()).strip()


class OutputBoundary:
    """The sole path for Rich writes made by the interactive TTY."""

    def __init__(self, console: Console) -> None:
        self._console = console

    @property
    def console(self) -> Console:
        return self._console

    async def render(self, renderable: Any, **print_kwargs: Any) -> None:
        app = get_app_or_none()
        if app is not None:
            await run_in_terminal(
                lambda: self._console.print(renderable, **print_kwargs)
            )
            return
        self._console.print(renderable, **print_kwargs)


class AssistantBodyRenderer:
    """Render one streamed assistant body exactly once in its terminal region."""

    def __init__(
        self,
        console: Console,
        *,
        live_factory: Callable[..., Live] = Live,
        markdown_factory: Callable[[str], Markdown] = Markdown,
        render_as_markdown: bool = True,
        refresh_per_second: float = 8.0,
    ) -> None:
        self._console = console
        self._live_factory = live_factory
        self._markdown_factory = markdown_factory
        self._render_as_markdown = render_as_markdown
        self._refresh_per_second = refresh_per_second
        self._buffer: list[str] = []
        self._live: Live | None = None

    def begin(self) -> None:
        self._buffer = []
        self._live = None

    def feed(self, text: str) -> None:
        if not text:
            return
        self._buffer.append(text)
        body = "".join(self._buffer)
        if self._console.is_terminal and self._live is None:
            self._live = self._live_factory(
                self._renderable(body),
                console=self._console,
                refresh_per_second=self._refresh_per_second,
            )
            self._live.start()
        elif self._live is not None:
            self._live.update(self._renderable(body))

    def finalize(self) -> None:
        body = "".join(self._buffer)
        live = self._live
        self._live = None
        if live is not None:
            try:
                if body:
                    live.update(self._renderable(body))
            finally:
                try:
                    live.stop()
                except Exception:
                    pass
            return
        if body.strip():
            self._console.print(self._renderable(body))

    def _renderable(self, body: str) -> Markdown | Text:
        if self._render_as_markdown:
            return self._markdown_factory(body)
        return Text(body)


class TtyToolRenderer(BaseToolRenderer):
    def render_tool(self, echo: ToolEcho) -> ChannelMessage | None:
        if echo.tool_name == "read_file":
            status = "File read" if echo.ok else "File read failed"
            return ChannelMessage(text=f"[read_file] {status} · {echo.elapsed_ms} ms")
        return super().render_tool(echo)


class TtyRenderer:
    """Render reasoning, tools, errors and assistant Markdown distinctly."""

    def __init__(
        self,
        output: OutputBoundary,
        *,
        live_factory: Callable[..., Live] = Live,
        markdown_factory: Callable[[str], Markdown] = Markdown,
    ) -> None:
        self._tool_renderer = TtyToolRenderer()
        self._output = output
        self._live_factory = live_factory
        self._markdown_factory = markdown_factory
        self._reasoning_open = False
        self._reasoning_live: Live | None = None
        self._reasoning_buffer = ""
        self._reasoning_preview = ""
        self._last_reasoning_chunk = ""

    def new_respondent(
        self,
        *,
        render_as_markdown: bool = True,
    ) -> AssistantBodyRenderer:
        return AssistantBodyRenderer(
            self._output.console,
            live_factory=self._live_factory,
            markdown_factory=self._markdown_factory,
            render_as_markdown=render_as_markdown,
        )

    async def connection_ready(self, socket_path: Path) -> None:
        await self._output.render(Text(f"connected to {socket_path}", style="dim"))

    async def help_hint(self) -> None:
        await self._output.render(
            Text(
                "type /exit or Ctrl-D to quit; choose numbered actions when offered",
                style="dim",
            )
        )

    async def task_attachment(self, path: str, file_name: str, caption: str) -> None:
        # Treat filenames as literal local paths. No Markdown, links or automatic opening.
        def literal(value: str) -> str:
            return "".join(char if char.isprintable() else "�" for char in value)

        body = Text("[task attachment] ", style="bold cyan")
        body.append(literal(file_name or Path(path).name), style="bold")
        if caption:
            body.append("\n" + literal(caption), style="default")
        body.append("\n" + literal(path), style="default")
        await self._output.render(body)

    async def control(self, text: str) -> None:
        await self.thinking_close()
        # A control card arrives complete. Print once, without Live's height limit.
        await self._output.render(control_markdown(text))

    async def tool_echo(self, frame: dict[str, Any]) -> None:
        if message := self._tool_renderer.render(frame):
            await self._output.render(Text(message.text))

    async def notification(self, text: str) -> None:
        body = str(text or "").strip()
        if body:
            await self._output.render(
                Group(
                    Text("[task notification]", style="bold cyan"),
                    self._markdown_factory(body),
                )
            )

    async def thinking_delta(self, text: str) -> None:
        if not self._reasoning_open:
            self._reasoning_open = True
            self._reasoning_buffer = ""
            self._reasoning_preview = ""
            self._last_reasoning_chunk = ""
            if self._output.console.is_terminal:
                self._reasoning_live = self._live_factory(
                    self._thinking_renderable(""),
                    console=self._output.console,
                    refresh_per_second=4.0,
                    transient=True,
                )
                self._reasoning_live.start()
            else:
                await self._output.render(self._thinking_renderable(""))
        preview = self._append_reasoning_preview(text)
        if preview == self._reasoning_preview:
            return
        self._reasoning_preview = preview
        if self._reasoning_live is not None:
            self._reasoning_live.update(self._thinking_renderable(preview))

    async def thinking_close(self) -> None:
        if not self._reasoning_open:
            return
        self._reasoning_open = False
        live = self._reasoning_live
        self._reasoning_live = None
        self._reasoning_buffer = ""
        self._reasoning_preview = ""
        self._last_reasoning_chunk = ""
        if live is not None:
            try:
                live.stop()
            except Exception:
                pass

    def _append_reasoning_preview(self, text: str) -> str:
        cleaned = "".join(
            character if character.isprintable() or character.isspace() else " "
            for character in str(text or "")
        )
        if not cleaned:
            return self._reasoning_preview
        normalized_chunk = " ".join(cleaned.split())
        if normalized_chunk and normalized_chunk == self._last_reasoning_chunk:
            return self._reasoning_preview
        self._last_reasoning_chunk = normalized_chunk
        self._reasoning_buffer = (self._reasoning_buffer + cleaned)[-_THINKING_PREVIEW_MAX_CHARS * 2 :]
        collapsed = " ".join(self._reasoning_buffer.split())
        if not any(character.isalnum() for character in collapsed):
            return self._reasoning_preview
        if len(collapsed) > _THINKING_PREVIEW_MAX_CHARS:
            collapsed = f"…{collapsed[-(_THINKING_PREVIEW_MAX_CHARS - 1):]}"
        return collapsed

    @staticmethod
    def _thinking_renderable(preview: str) -> Text:
        suffix = f" {preview}" if preview else " …"
        return Text(f"[thinking]{suffix}", style="dim italic", overflow="ellipsis", no_wrap=True)

    async def tool_call(self, name: str, args: object = None) -> None:
        if show_tool_activity(name, args):
            await self.thinking_close()
            await self._output.render(Text(f"[tool] {name}", style="cyan"))

    async def interaction(self, interaction: TtyInteraction) -> None:
        await self.thinking_close()
        renderables: list[Any] = []
        if interaction.text.strip():
            if interaction.interaction_kind in CONTROL_CARDS:
                renderables.append(control_markdown(interaction.text))
            else:
                renderables.append(self._markdown_factory(interaction.text))
        if interaction.options:
            choices = Text()
            for index, option in enumerate(interaction.options, start=1):
                choices.append(f"  {index}. ", style="bold cyan")
                choices.append(option.label)
                choices.append("\n")
            choices.append("  0. ", style="dim cyan")
            choices.append("Cancel", style="dim")
            renderables.append(choices)
        if renderables:
            await self._output.render(Group(*renderables))

    async def invalid_selection(self, option_count: int) -> None:
        await self._output.render(
            Text(
                f"Choose a number from 1 to {option_count}, or 0 to cancel.",
                style="yellow",
            )
        )

    async def error(self, kind: str, text: str) -> None:
        await self.thinking_close()
        prefix = {
            "llm": "[llm-error]",
            "protocol": "[error]",
            "connection": "[error]",
        }.get(kind, "[error]")
        await self._output.render(Text(f"{prefix} {text}", style="red"))

    async def newline(self) -> None:
        await self._output.render("")
