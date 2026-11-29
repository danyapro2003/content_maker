"""Direct platform clients for the Windows publication queue (standard library only)."""
import base64
import ctypes
import hashlib
import http.client
import json
import re
import secrets
import socket
import time
import webbrowser
from contextlib import contextmanager
from contextvars import ContextVar
from ctypes import wintypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlencode, urlsplit


PLATFORMS = ("YouTube", "TikTok", "ВКонтакте", "Instagram Reels", "Telegram", "RUTUBE API", "RUTUBE Студия")
TT = "https://open.tiktokapis.com/v2/"
TIKTOK_DIRECT = "tiktok_direct"
META = "https://graph.facebook.com/v24.0/"
INSTAGRAM = "https://graph.instagram.com/v24.0/"
INSTAGRAM_LOGIN = "instagram_login"
PROXY_TARGETS = {
    "YouTube": "https://www.youtube.com/generate_204",
    "Instagram Reels": "https://graph.facebook.com/",
    "TikTok": "https://open.tiktokapis.com/",
}
proxy_port = ContextVar("proxy_port", default=0)


class PublishError(Exception):
    """Safe user-facing text, without tokens or signed URLs."""


class Rejected(PublishError):
    """The platform explicitly rejected the request."""


class Processing(Exception):
    """An uploaded Instagram container needs a later status check."""


@contextmanager
def local_http_proxy(port):
    token = proxy_port.set(port)
    try:
        yield
    finally:
        proxy_port.reset(token)


def proxy_is_listening(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=2):
            return True
    except OSError:
        return False


class Blob(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("data", ctypes.c_void_p)]


def protect(data, decrypt=False):
    """DPAPI, current Windows user. No credentials on process command lines."""
    buf = ctypes.create_string_buffer(data)
    src = Blob(len(data), ctypes.cast(buf, ctypes.c_void_p))
    dst = Blob()
    func = (ctypes.windll.crypt32.CryptUnprotectData if decrypt
            else ctypes.windll.crypt32.CryptProtectData)
    if not func(ctypes.byref(src), None, None, None, None, 1, ctypes.byref(dst)):
        raise PublishError("Windows не смогла открыть или сохранить учётные данные.")
    try:
        return ctypes.string_at(dst.data, dst.size)
    finally:
        ctypes.windll.kernel32.LocalFree(ctypes.c_void_p(dst.data))


def request(method, url, *, headers=None, body=None, form=None, document=None, check_only=False):
    target = urlsplit(url)
    if target.scheme != "https" or not target.hostname or target.username or target.password:
        raise PublishError("Площадка вернула некорректный адрес загрузки.")
    headers = dict(headers or {})
    if document is not None:
        body = json.dumps(document, ensure_ascii=False).encode()
        headers["Content-Type"] = "application/json"
    if form is not None:
        body = urlencode(form).encode()
        headers["Content-Type"] = "application/x-www-form-urlencoded"
    port = proxy_port.get()
    if port:
        connection = http.client.HTTPSConnection("127.0.0.1", port, timeout=12 if check_only else 90)
        connection.set_tunnel(target.hostname, target.port or 443)
    else:
        connection = http.client.HTTPSConnection(target.hostname, target.port, timeout=90)
    try:
        connection.request(method, target.path + ("?" + target.query if target.query else ""), body, headers)
        resp = connection.getresponse()
        if check_only:
            return resp.status, {}
        data = resp.read(2_000_000)
        try:
            result = json.loads(data) if data else {}
        except ValueError:
            result = {}
        if not 200 <= resp.status < 300:
            error = result.get("error", "") if isinstance(result, dict) else ""
            code = error.get("code", "") if isinstance(error, dict) else error
            safe = re.sub(r"[^a-zA-Z0-9_-]", "", str(code))[:64]
            exception = Rejected if 400 <= resp.status < 500 and resp.status != 408 else PublishError
            detail = f"Площадка ответила HTTP {resp.status} {safe}".strip()
            if target.hostname == "open.tiktokapis.com" and isinstance(error, dict):
                log_id = error.get("log_id") or error.get("logid") or ""
                if isinstance(log_id, str) and re.fullmatch(r"[a-zA-Z0-9_-]{1,100}", log_id):
                    detail += f" (TikTok log ID {log_id})"
            raise exception(detail)
        return result, dict((k.lower(), v) for k, v in resp.getheaders())
    finally:
        connection.close()


def vk(api, token, **params):
    result, _ = request("POST", "https://api.vk.com/method/" + api,
                        form=dict(params, access_token=token, v="5.199"))
    if "response" not in result:
        code = result.get("error", {}).get("error_code", "?")
        raise PublishError(f"VK API: ошибка {code}. Проверь права пользовательского токена.")
    return result["response"]


def telegram(token, api, **kwargs):
    if not re.fullmatch(r"[0-9]+:[a-zA-Z0-9_-]+", token):
        raise PublishError("Неверный формат токена Telegram-бота.")
    resp, _ = request("POST", f"https://api.telegram.org/bot{token}/{api}", **kwargs)
    if not resp.get("ok"):
        raise PublishError("Telegram отклонил запрос.")
    return resp["result"]


def tt(token, api, document):
    result, _ = request("POST", TT + api, headers={"Authorization": "Bearer " + token}, document=document)
    err = result.get("error", {}).get("code")
    if err != "ok":
        raise PublishError(f"TikTok: {err or 'неполный ответ'}.")
    return result["data"]


def tiktok_creator(creds):
    return tt(creds["access_token"], "post/publish/creator_info/query/", {})


def tiktok_post_info(job, creator):
    options = json.loads(job["tiktok_options"])
    visibility = options["privacy_level"]
    if visibility not in creator["privacy_level_options"]:
        raise Rejected("Выбранная видимость TikTok больше недоступна.")
    if not 0 < options["duration_ms"] <= 1000 * creator["max_video_post_duration_sec"]:
        raise Rejected("Длительность клипа превышает лимит аккаунта TikTok.")
    info = {"privacy_level": visibility, "title": options.get("caption", combined_caption(job))}
    if len(info["title"].encode("utf-16-le")) > 4400:
        raise Rejected("Подпись TikTok превышает 2200 символов.")
    for interaction in ("comment", "duet", "stitch"):
        enabled = options[interaction]
        if enabled and creator[interaction + "_disabled"]:
            raise Rejected("Настройки взаимодействия TikTok изменились. Проверь публикацию.")
        info["disable_" + interaction] = not enabled
    if options["brand_content_toggle"] and visibility not in ("PUBLIC_TO_EVERYONE", "MUTUAL_FOLLOW_FRIENDS"):
        raise Rejected("Для платного партнёрства выбери видимость для всех или друзей.")
    for field in ("brand_content_toggle", "brand_organic_toggle"):
        info[field] = options[field]
    return info


def token_request(platform, creds, fields):
    google = platform == "YouTube"
    key = "client_id" if google else "client_key"
    url = "https://oauth2.googleapis.com/token" if google else TT + "oauth/token/"
    values, _ = request("POST", url, form={key: creds["client"], "client_secret": creds["secret"], **fields})
    if not values.get("access_token"):
        raise PublishError("Площадка не выдала токен доступа.")
    creds.update(access_token=values["access_token"], expires=time.time() + int(values["expires_in"]))
    if values.get("refresh_token"):
        creds["refresh_token"] = values["refresh_token"]
    return values


def authorize(platform, creds):
    google = platform == "YouTube"
    state, verifier = secrets.token_urlsafe(32), secrets.token_urlsafe(60)
    digest = hashlib.sha256(verifier.encode()).digest()
    challenge = base64.urlsafe_b64encode(digest).decode().rstrip("=") if google else digest.hex()
    answer = {}

    class Callback(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            path = urlsplit(self.path)
            query = parse_qs(path.query)
            valid = path.path == "/callback/" and secrets.compare_digest(query.get("state", [""])[0], state)
            self.send_response(200 if valid else 400)
            self.end_headers()
            if valid:
                answer.update(code=query.get("code", [""])[0], error=query.get("error", [""])[0])
                self.wfile.write(b"Return to Content Clipper.")
    with ThreadingHTTPServer(("127.0.0.1", 0 if google else 48765), Callback) as server:
        redirect = f"http://127.0.0.1:{server.server_port}/callback/"
        params = dict(redirect_uri=redirect, response_type="code", state=state,
                      code_challenge=challenge, code_challenge_method="S256")
        if google:
            scope = "https://www.googleapis.com/auth/youtube."
            params.update(client_id=creds["client"], scope=scope+"upload "+scope+"readonly",
                          access_type="offline", prompt="select_account consent")
            url = "https://accounts.google.com/o/oauth2/v2/auth"
        else:
            posting_scope = "video.publish" if creds.get("auth_method") == TIKTOK_DIRECT else "video.upload"
            params.update(client_key=creds["client"], scope="user.info.basic," + posting_scope)
            url = "https://www.tiktok.com/v2/auth/authorize/"
        if not webbrowser.open(url + "?" + urlencode(params)):
            raise PublishError("Не удалось открыть браузер для входа.")
        until = time.monotonic() + 180
        server.timeout = 1
        while not answer and time.monotonic() < until:
            server.handle_request()
    if answer.get("error"):
        raise Rejected(f"{platform} отклонил вход. Проверь сообщение в браузере и повтори подключение.")
    if not answer.get("code"):
        raise PublishError("Подтверждение входа не пришло. Проверь сообщение в браузере и повтори подключение.")
    tokens = token_request(platform, creds, dict(grant_type="authorization_code", code=answer["code"],
                  redirect_uri=redirect, code_verifier=verifier))
    if platform == "TikTok" and creds.get("auth_method") == TIKTOK_DIRECT:
        if "video.publish" not in re.split(r"[,\s]+", tokens.get("scope") or ""):
            raise Rejected("TikTok не выдал право video.publish. Проверь Direct Post в настройках приложения.")
    if not creds.get("refresh_token"):
        raise PublishError("Для расписания требуется повторный вход с разрешением автономного доступа.")


def connect_account(platform, creds):
    if platform in ("YouTube", "TikTok"):
        authorize(platform, creds)
        auth = {"Authorization": "Bearer " + creds["access_token"]}
        if platform == "YouTube":
            data, _ = request("GET", "https://www.googleapis.com/youtube/v3/channels?part=snippet&mine=true", headers=auth)
            if len(data.get("items", [])) != 1:
                raise PublishError("Выбери один конкретный YouTube-канал при входе.")
            channel = data["items"][0]
            return channel["id"], channel["snippet"]["title"]
        data, _ = request("GET", TT + "user/info/?fields=open_id,display_name", headers=auth)
        user = data["data"]["user"]
        return user["open_id"], user["display_name"]
    if platform == "Instagram Reels":
        if creds.get("auth_method") == INSTAGRAM_LOGIN:
            auth = {"Authorization": "Bearer " + creds["token"]}
            try:
                profile, _ = request("GET", INSTAGRAM + "me?fields=user_id,username", headers=auth)
            except Rejected as error:
                raise Rejected("Instagram не принял токен пользователя. Получи новый токен в Meta App Dashboard.") from error
            account = (profile["data"] or [{}])[0] if isinstance(profile.get("data"), list) else profile
            account_id = str(account.get("user_id", ""))
            if not re.fullmatch(r"[0-9]+", account_id) or not account.get("username"):
                raise PublishError("Instagram не вернул ID и имя профессионального профиля.")
            try:
                request("GET", INSTAGRAM + account_id + "/content_publishing_limit?fields=quota_usage", headers=auth)
            except Rejected as error:
                raise Rejected("Instagram не подтвердил право публикации. Проверь разрешение instagram_business_content_publish.") from error
            creds.update(ig_id=account_id, refresh_after=time.time() + 86400)
            return account_id, "@" + account["username"]
        page, _ = request("GET", META + "me?" + urlencode({"fields":"instagram_business_account{id,username}"}),
                          headers={"Authorization": "Bearer " + creds["token"]})
        account = page.get("instagram_business_account") or {}
        if not account.get("id"):
            raise PublishError("У Facebook-страницы нет связанного профессионального Instagram-аккаунта.")
        creds["ig_id"] = str(account["id"])
        return creds["ig_id"], "@" + account["username"]
    if platform == "RUTUBE Студия":
        channel = creds["channel"].strip()
        if not re.fullmatch(r"[0-9]+", channel):
            raise PublishError("Введи числовой ID канала из ссылки rutube.ru/channel/…")
        return channel, "Канал " + channel
    if platform == "RUTUBE API":
        refresh_rutube(creds)
        payload = creds["access_token"].split(".")[1]
        identity = json.loads(base64.urlsafe_b64decode(payload + "=" * (-len(payload) % 4)))
        account_id = str(identity["rupass_id"])
        return account_id, creds["name"].strip() + " · " + account_id
    if platform == "ВКонтакте":
        user = vk("users.get", creds["token"])[0]
        return str(user["id"]), user["first_name"] + " " + user["last_name"]
    if platform == "Telegram":
        bot = telegram(creds["token"], "getMe")
        chat = telegram(creds["token"], "getChat", form={"chat_id": creds["channel"]})
        if chat["type"] != "channel":
            raise PublishError("Выбери Telegram-канал для публикаций.")
        member = telegram(creds["token"], "getChatMember", form={"chat_id": chat["id"], "user_id": bot["id"]})
        if member["status"] != "creator" and not member.get("can_post_messages"):
            raise PublishError("Боту нужно право публикации в этом канале.")
        creds["channel"] = str(chat["id"])
        return creds["channel"], chat["title"]
    raise PublishError("Неизвестная площадка.")


def parts(path, field, fields):
    boundary = secrets.token_hex(24)
    head = b""
    for key, value in fields.items():
        head += (f'--{boundary}\r\nContent-Disposition: form-data; name="{key}"\r\n\r\n{value}\r\n').encode()
    head += (f'--{boundary}\r\nContent-Disposition: form-data; name="{field}"; filename="clip.mp4"\r\n'
             'Content-Type: video/mp4\r\n\r\n').encode()
    tail = f"\r\n--{boundary}--\r\n".encode()

    def stream():
        yield head
        with path.open("rb") as f:
            while chunk := f.read(256*1024):
                yield chunk
        yield tail
    return {"headers": {"Content-Type": "multipart/form-data; boundary=" + boundary,
                        "Content-Length": str(len(head) + path.stat().st_size + len(tail))}, "body": stream()}


def refresh_rutube(creds):
    result, _ = request("POST", "https://pass.rutube.ru/api/v3/accounts/token",
                        document={"refresh_token": creds["refresh_token"]})
    creds.update(access_token=result["access_token"], refresh_token=result.get("refresh_token") or creds["refresh_token"],
                 expires=time.time() + int(result["expires_in"]))


def refresh_instagram(creds, remember):
    params = urlencode({"grant_type": "ig_refresh_token", "access_token": creds["token"]})
    try:
        result, _ = request("GET", "https://graph.instagram.com/refresh_access_token?" + params)
    except Rejected as error:
        raise Rejected("Не удалось обновить токен Instagram. Проверь доступ в Meta и переподключи профиль с новым токеном.") from error
    if not result.get("access_token") or not result.get("expires_in"):
        raise PublishError("Instagram не подтвердил обновление токена.")
    creds.update(token=result["access_token"], refresh_after=time.time() + int(result["expires_in"]) / 2)
    remember(creds)


def instagram_video_url(job):
    source = (job.get("source_url") or "").strip()
    try:
        url = urlsplit(source)
        if url.scheme == "https" and url.hostname and not (
                url.username is not None or url.password is not None or url.fragment
                or any(char.isspace() for char in source)):
            return source
    except ValueError:
        pass
    raise Rejected("Для Instagram Login укажи прямую HTTPS-ссылку на MP4, доступную серверам Meta.")


def upload_reel(job, creds, path, remember):
    direct = creds.get("auth_method") == INSTAGRAM_LOGIN
    base = INSTAGRAM if direct else META
    if direct and time.time() >= creds["refresh_after"]:
        refresh_instagram(creds, remember)
    auth = {"Authorization": "Bearer " + creds["token"]}
    channel = base + creds["ig_id"]
    if job.get("remote"):
        container = job["remote"]
        result, _ = request("GET", base + container + "?fields=status_code", headers=auth)
        state = result.get("status_code")
        if state == "FINISHED":
            result, _ = request("POST", channel + "/media_publish", headers=auth, document={"creation_id":container})
            return "Reels опубликован", result["id"]
        if state == "IN_PROGRESS":
            raise Processing(container)
        if state in ("ERROR", "EXPIRED"):
            raise Rejected("Meta завершила обработку Reels с ошибкой: " + state)
        raise PublishError("Проверь состояние контейнера Reels в Meta.")
    document = {"media_type": "REELS", "caption": combined_caption(job)}
    if direct:
        document["video_url"] = instagram_video_url(job)
    else:
        document["upload_type"] = "resumable"
    info, _ = request("POST", channel + "/media", headers=auth, document=document)
    if direct:
        raise Processing(info["id"])
    uri = info.get("uri", "")
    if urlsplit(uri).hostname != "rupload.facebook.com":
        raise PublishError("Meta не вернула адрес загрузки Reels. Проверь доступ Facebook Login for Business.")
    size = str(path.stat().st_size)
    with path.open("rb") as movie:
        uploaded, _ = request("POST", uri, headers={"Authorization":"OAuth " + creds["token"], "offset":"0",
                              "file_size":size, "Content-Length":size, "Content-Type":"application/octet-stream"}, body=movie)
    if not uploaded.get("success"):
        raise PublishError("Meta отклонила файл Reels.")
    container = info["id"]
    raise Processing(container)


def combined_caption(job):
    return (job["title"].strip() + "\n" + job["caption"].strip()).strip()


def upload(job, creds, remember):
    platform = job["platform"]
    path = Path(job["file"])
    if platform == "Instagram Reels":
        return upload_reel(job, creds, path, remember)
    if platform == "RUTUBE API":
        if creds["expires"] <= time.time() + 120:
            refresh_rutube(creds)
            remember(creds)
        result, _ = request("POST", "https://rutube.ru/api/video/",
            headers={"Authorization":"Bearer " + creds["access_token"]},
            document={"url":job["source_url"], "title":job["title"], "description":job["caption"], "is_hidden":False})
        return "RUTUBE принял ссылку на обработку", result["video_id"]
    if platform in ("YouTube", "TikTok") and creds["expires"] <= time.time() + 120:
        token_request(platform, creds, {"grant_type": "refresh_token", "refresh_token": creds["refresh_token"]})
        remember(creds)
    if platform == "YouTube":
        size = path.stat().st_size
        auth = {"Authorization": "Bearer " + creds["access_token"]}
        data = {"snippet": {"title": job["title"], "description": job["caption"]},
                "status": {"privacyStatus": job["privacy"]}}
        _, headers = request("POST", "https://www.googleapis.com/upload/youtube/v3/videos?uploadType=resumable&part=snippet,status",
            headers={**auth, "X-Upload-Content-Length": str(size), "X-Upload-Content-Type": "video/mp4"}, document=data)
        session = headers.get("location", "")
        if not (urlsplit(session).hostname or "").endswith(".googleapis.com"):
            raise PublishError("Google не вернул адрес загрузки.")
        with path.open("rb") as f:
            result, _ = request("PUT", session, headers={**auth, "Content-Type": "video/mp4", "Content-Length": str(size)}, body=f)
        return "Видео принято YouTube", result["id"]
    if platform == "ВКонтакте":
        data = vk("video.save", creds["token"], name=job["title"], description=job["caption"], wallpost=1)
        result, _ = request("POST", data["upload_url"], **parts(path, "video_file", {}))
        if result.get("error") or not result.get("video_id"):
            raise PublishError("VK не подтвердил приём видео. Проверь аккаунт.")
        return "Видео принято VK", f"{data['owner_id']}_{result['video_id']}"
    if platform == "Telegram":
        result = telegram(creds["token"], "sendVideo", **parts(path, "video", {
            "chat_id": creds["channel"], "caption": (job["title"]+"\n"+job["caption"]).strip(), "supports_streaming":"true"}))
        return "Опубликовано", str(result["message_id"])
    if platform != "TikTok":
        raise PublishError("Неизвестная площадка.")
    token = creds["access_token"]
    direct = creds.get("auth_method") == TIKTOK_DIRECT
    if direct and job.get("remote"):
        result = tt(token, "post/publish/status/fetch/", {"publish_id":job["remote"]})
        if result.get("status") == "PUBLISH_COMPLETE":
            return "Опубликовано в TikTok", job["remote"]
        if result.get("status") == "FAILED":
            reason = re.sub(r"[^a-zA-Z0-9_-]", "", str(result.get("fail_reason", "")))[:80]
            raise Rejected(f"TikTok отклонил публикацию ({reason}).")
        raise Processing(job["remote"])
    size = path.stat().st_size
    chunk = size if size <= 64_000_000 else 16 * 1024 * 1024
    count = size // chunk
    if count > 1000:
        raise PublishError("Файл превышает ограничение загрузки TikTok.")
    document = {"source_info": {"source": "FILE_UPLOAD", "video_size": size,
                                "chunk_size": chunk, "total_chunk_count": count}}
    endpoint = "post/publish/inbox/video/init/"
    if direct:
        endpoint = "post/publish/video/init/"
        document["post_info"] = tiktok_post_info(job, tiktok_creator(creds))
    try:
        result = tt(token, endpoint, document)
    except PublishError as err:
        raise type(err)(f"TikTok отклонил подготовку загрузки. {err}") from err
    with path.open("rb") as f:
        for i in range(count):
            start = f.tell()
            block = f.read(size-start if i==count-1 else chunk)
            try:
                request("PUT", result["upload_url"], headers={"Content-Type":"video/mp4",
                    "Content-Range": f"bytes {start}-{start+len(block)-1}/{size}"}, body=block)
            except PublishError as err:
                raise type(err)(f"TikTok, передача части {i + 1} из {count}. {err}") from err
    if direct:
        raise Processing(result["publish_id"])
    return "Передано TikTok · заверши публикацию во входящих", result["publish_id"]
