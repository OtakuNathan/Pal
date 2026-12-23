"""Run only on the Bot owner. Read both secrets from private files."""
import argparse
import json
import re
import sys
from pathlib import Path
from urllib.request import build_opener, HTTPRedirectHandler, Request
from urllib.parse import urlsplit


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('action', choices=('inspect', 'enable', 'disable'))
    parser.add_argument('token', type=Path)
    parser.add_argument('tenant', type=Path)
    args = parser.parse_args()
    for path in (args.token, args.tenant):
        if path.is_symlink() or not path.is_file() or path.stat().st_mode & 0o077:
            parser.error('private credential files required')
    token = args.token.read_text().strip()
    settings = json.loads(args.tenant.read_text())
    origin = settings['origin']
    parsed = urlsplit(origin)
    if (parsed.scheme != 'https' or not parsed.hostname or parsed.username or
            parsed.path or parsed.query or parsed.fragment or
            not re.fullmatch('[A-Za-z0-9_-]{1,128}', settings['id'])):
        parser.error('invalid HTTPS origin or identifier')
    url = origin + '/telegram-relay/v1/' + settings['id'] + '/webhook'

    def api(method, **payload):
        req = Request('https://api.telegram.org/bot' + token + '/' + method,
                      data=json.dumps(payload).encode(), headers={'Content-Type': 'application/json'})
        with build_opener(NoRedirect()).open(req, timeout=12) as response:
            result = json.load(response)
        if result.get('ok') is not True:
            sys.exit('Bot API refused ' + method)
        return result['result']

    if str(api('getMe')['id']) != settings['bot']:
        sys.exit('wrong bot')
    info = api('getWebhookInfo')
    if info['url'] not in ('', url):
        sys.exit('unexpected webhook, left unchanged')
    if args.action == 'enable':
        api('setWebhook', url=url, secret_token=settings['secret'], max_connections=1,
            allowed_updates=['message', 'callback_query'], drop_pending_updates=False)
    elif args.action == 'disable' and info['url']:
        api('deleteWebhook', drop_pending_updates=False)
    info = api('getWebhookInfo')
    if args.action != 'inspect' and info['url'] != (url if args.action == 'enable' else ''):
        sys.exit('webhook transition unconfirmed')
    print('webhook', bool(info['url']), 'pending', info['pending_update_count'],
          'last_error_at', info.get('last_error_date'))


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        sys.exit('Bot API setup failed: ' + type(exc).__name__ + '. Inspect before retry.')
