"""Local durable scheduling. Each invocation receives one JSON request on stdin."""
import json
import msvcrt
import random
import sqlite3
import sys
import time
from contextlib import closing, contextmanager
from bisect import bisect_left
from pathlib import Path
from urllib.parse import urlsplit

from publish_platforms import (INSTAGRAM, INSTAGRAM_LOGIN, PLATFORMS, PROXY_TARGETS, Processing, PublishError,
                               Rejected, combined_caption, connect_account, instagram_video_url, local_http_proxy,
                               protect, proxy_is_listening, request, upload, TIKTOK_DIRECT, tiktok_creator, token_request)

CLIP_LANGUAGES = ("ru", "en")


def database(directory):
    directory.mkdir(parents=True, exist_ok=True)
    db = sqlite3.connect(directory / "publications.sqlite3", timeout=10)
    db.row_factory = sqlite3.Row
    db.execute("PRAGMA foreign_keys=ON")
    db.executescript("""
        CREATE TABLE IF NOT EXISTS accounts(
            id INTEGER PRIMARY KEY, platform TEXT NOT NULL, remote TEXT NOT NULL,
            name TEXT NOT NULL, credentials BLOB NOT NULL, auth_method TEXT NOT NULL DEFAULT '',
            language TEXT NOT NULL DEFAULT '',
            UNIQUE(platform,remote));
        CREATE TABLE IF NOT EXISTS jobs(
            id INTEGER PRIMARY KEY, account INTEGER NOT NULL REFERENCES accounts,
            file TEXT NOT NULL, size INTEGER NOT NULL, modified INTEGER NOT NULL,
            title TEXT NOT NULL, caption TEXT NOT NULL, privacy TEXT NOT NULL,
            due INTEGER NOT NULL, state TEXT NOT NULL, detail TEXT DEFAULT '', remote TEXT DEFAULT '',
            source_url BLOB, poll_after INTEGER NOT NULL DEFAULT 0);
        CREATE UNIQUE INDEX IF NOT EXISTS pending_job ON jobs(account,file,due)
            WHERE state IN ('waiting','running','processing');
        CREATE TABLE IF NOT EXISTS preferences(key TEXT PRIMARY KEY, value TEXT NOT NULL);
    """)
    account_columns = {
        "auth_method": "ALTER TABLE accounts ADD COLUMN auth_method TEXT NOT NULL DEFAULT ''",
        "language": "ALTER TABLE accounts ADD COLUMN language TEXT NOT NULL DEFAULT ''",
    }
    if set(account_columns) - {column["name"] for column in db.execute("PRAGMA table_info(accounts)")}:
        with db:
            db.execute("BEGIN IMMEDIATE")
            existing = {column["name"] for column in db.execute("PRAGMA table_info(accounts)")}
            for name, migration in account_columns.items():
                if name not in existing:
                    db.execute(migration)
    if "tiktok_options" not in {r["name"] for r in db.execute("PRAGMA table_info(jobs)")}:
        with db:
            db.execute("BEGIN IMMEDIATE")
            if "tiktok_options" not in {r["name"] for r in db.execute("PRAGMA table_info(jobs)")}:
                db.execute("ALTER TABLE jobs ADD COLUMN tiktok_options TEXT NOT NULL DEFAULT ''")
    return db


def snapshot(db):
    return {
        "accounts": [dict(r) for r in db.execute(
            "SELECT id,platform,name,auth_method,language FROM accounts WHERE length(credentials)>0 ORDER BY platform,name")],
        "network": network_settings(db),
        "jobs": [dict(r) for r in db.execute("""SELECT j.id, j.file, j.size, j.modified/1000000 AS modified_ms,
                j.title,j.caption,j.privacy,j.due,j.state,j.poll_after,
                j.detail,j.remote,a.name,a.platform FROM jobs j JOIN accounts a ON a.id=j.account
                ORDER BY CASE j.state WHEN 'running' THEN 0 WHEN 'manual' THEN 1 WHEN 'waiting' THEN 2 ELSE 3 END,
                CASE WHEN j.state='waiting' THEN j.due ELSE -j.due END,j.id""")]
    }


def network_settings(db):
    saved = db.execute("SELECT value FROM preferences WHERE key='network'").fetchone()
    return json.loads(saved["value"]) if saved else {
        "enabled":False,"port":10809,"platforms":["YouTube","Instagram Reels"]
    }


def validate_network(settings):
    port = int(settings["port"])
    sites = list(dict.fromkeys(settings["platforms"]))
    if not 1 <= port <= 65535 or any(site not in PROXY_TARGETS for site in sites):
        raise PublishError("Проверь порт и список площадок для прокси.")
    return {"enabled":bool(settings["enabled"]),"port":port,"platforms":sites}


def port_for(db, platform):
    settings = network_settings(db)
    return settings["port"] if settings["enabled"] and platform in settings["platforms"] else 0


def validate(job, platform, size):
    if not job["title"].strip():
        raise PublishError("Введи название клипа.")
    if platform == "YouTube":
        if len(job["title"]) > 100 or len(job["caption"].encode()) > 5000:
            raise PublishError("YouTube: до 100 символов в названии и 5000 байт в описании.")
        if job["privacy"] not in ("public","unlisted","private"):
            raise PublishError("Выбери видимость видео для YouTube.")
    if platform == "Telegram":
        if size > 50 * 1024**2 or len((job["title"]+"\n"+job["caption"]).strip()) > 1024:
            raise PublishError("Telegram Bot API: до 50 МБ и до 1024 символов названия с подписью.")
    if platform == "Instagram Reels" and len(combined_caption(job)) > 2200:
        raise PublishError("Instagram Reels: до 2200 символов в названии с подписью.")
    if platform == "RUTUBE API":
        url = urlsplit(job.get("source_url", "").strip())
        if url.scheme not in ("https","http","ftp") or not url.hostname:
            raise PublishError("Для партнёрской загрузки RUTUBE укажи прямую ссылку на этот MP4.")
        if len(job["title"]) > 100 or len(job["caption"]) > 5000:
            raise PublishError("RUTUBE: до 100 символов в названии и 5000 в описании.")


def schedule(db, args):
    path = Path(args["file"]).resolve(strict=True)
    info = path.stat()
    if not path.is_file() or path.suffix.lower() != ".mp4" or info.st_size == 0:
        raise PublishError("Выбери готовый MP4.")
    due = int(args["due"])
    if not args["accounts"]:
        raise PublishError("Отметь хотя бы один аккаунт.")
    with db:
        db.execute("BEGIN IMMEDIATE")
        for account in set(args["accounts"]):
            profile = db.execute("SELECT platform,auth_method FROM accounts WHERE id=? AND length(credentials)>0",
                                 (account,)).fetchone()
            if not profile:
                raise PublishError("Аккаунт уже отключён.")
            validate(args, profile["platform"], info.st_size)
            url = None
            if profile["auth_method"] == INSTAGRAM_LOGIN:
                url = protect(instagram_video_url(args).encode())
            elif profile["platform"] == "RUTUBE API":
                url = protect(args["source_url"].strip().encode())
            insert_job(db, account, path, info, args, due, url, profile["auth_method"])


def insert_job(db, account, path, info, job, due, url=None, method=""):
    options = job.get("direct_posts", {}).get(str(account))
    if (method == TIKTOK_DIRECT) != bool(options):
        raise PublishError("Режим TikTok изменился. Подтверди настройки публикации заново.")
    if options:
        if (options.get("consent") is not True or not options.get("privacy_level")
                or options.get("duration_ms", 0) <= 0 or options.get("size") != info.st_size
                or options.get("modified_ms") != info.st_mtime_ns // 1_000_000):
            raise PublishError("Клип или параметры TikTok изменились. Проверь публикацию заново.")
        flags = ("comment", "duet", "stitch", "brand_content_toggle", "brand_organic_toggle")
        if any(type(options.get(flag)) is not bool for flag in flags):
            raise PublishError("Проверь параметры взаимодействия и рекламы в TikTok.")
        if len(options.get("caption", combined_caption(job)).encode("utf-16-le")) > 4400:
            raise PublishError("Подпись TikTok превышает 2200 символов.")
    db.execute("""INSERT INTO jobs(account,file,size,modified,title,caption,privacy,due,state,source_url,tiktok_options)
        VALUES(?,?,?,?,?,?,?,?,'waiting',?,?)""", (account,str(path),info.st_size,info.st_mtime_ns,
        job["title"].strip(),job["caption"].strip(),job["privacy"],due,url,json.dumps(options) if options else ""))


def plan_accounts(db, ids):
    profiles = {}
    for account in dict.fromkeys(ids):
        profile = db.execute("SELECT id,platform,name,auth_method,language FROM accounts WHERE id=? AND length(credentials)>0",
                             (account,)).fetchone()
        if not profile:
            raise PublishError("Аккаунт отключён. Построй расписание заново.")
        if profile["platform"] in ("RUTUBE API", "RUTUBE Студия"):
            raise PublishError("Для RUTUBE планируй клипы отдельно: нужен URL файла или ручная загрузка.")
        if profile["auth_method"] == INSTAGRAM_LOGIN:
            raise PublishError("Для Instagram Login планируй клипы отдельно и указывай HTTPS-ссылку на каждый MP4.")
        profiles[account] = profile
    return profiles


def file_version(path, size, modified):
    return (str(Path(path)).casefold(), size, modified // 1000000)


def plan_history(db, account):
    tracked = db.execute("""SELECT file,size,modified,state,due FROM jobs WHERE account=?
        AND state IN ('waiting','running','processing','accepted','manual','unknown')""", (account,)).fetchall()
    return [j["due"] for j in tracked], tracked


def platform_history(db, platform):
    versions, unknown = set(), set()
    for job in db.execute("""SELECT j.file,j.size,j.modified,j.state FROM jobs j JOIN accounts a ON a.id=j.account
            WHERE a.platform=? AND j.state IN ('waiting','running','processing','accepted','manual','unknown')""", (platform,)):
        key = file_version(job["file"], job["size"], job["modified"])
        versions.add(key)
        if job["state"] == "unknown":
            unknown.add(key)
    return versions, unknown


def slot_conflicts(slot, due):
    if "interval" in slot:
        return abs(slot["due"] - due) < slot["interval"]
    return slot["start"] <= due < slot["end"]


def movie_order(groups, start_at, tracked):
    # Each group is a film. Keep the larger groups in rotation so smaller
    # ones are still available to separate their clips later in the plan.
    project_keys = {str(Path(group)).casefold(): group for group in groups if group}
    occupied_movies = []
    for job in tracked:
        project = next((project_keys[str(parent).casefold()] for parent in Path(job["file"]).parents
                        if str(parent).casefold() in project_keys), None)
        if project is not None:
            occupied_movies.append((job["due"], project))
    occupied_movies.sort()
    movie_dates = [due for due, _ in occupied_movies]
    last_due, last_movie = start_at, None

    def pick(slot):
        nonlocal last_due, last_movie
        when = slot["due"]
        previous = bisect_left(movie_dates, when) - 1
        before = last_movie
        if previous >= 0 and (before is None or movie_dates[previous] > last_due):
            before = occupied_movies[previous][1]
        after = occupied_movies[previous+1][1] if previous+1 < len(occupied_movies) else None
        choices = [group for group in groups if group != before] or list(groups)
        if len(choices) > 1:
            viable = [group for group in choices if group != after]
            largest = max(len(groups[group]) for group in viable)
            choices = [group for group in viable if len(groups[group]) == largest]
        group = random.choice(choices)
        clip = groups[group].pop()
        if not groups[group]:
            del groups[group]
        last_due, last_movie = when, group
        return clip

    return pick


def preview_batch(db, args):
    now = time.time()
    rows = []
    skipped = 0
    uncertain = 0
    invalid = []
    profiles = plan_accounts(db, args["accounts"])
    clips = args["clips"]
    language_slots = args.get("slots_by_language")
    automatic = language_slots is not None
    mixed = any(clip.get("project") for clip in clips)
    if not mixed:
        clips = sorted(clips, key=lambda clip: -clip.get("score",0))
    destinations = {}
    for account, profile in profiles.items():
        language = profile["language"] if automatic else args.get("language", "")
        if automatic and language not in CLIP_LANGUAGES:
            continue
        if profile["language"] and language and profile["language"] != language:
            raise PublishError("Метка языка аккаунта изменилась. Построй расписание заново.")
        destinations.setdefault((profile["platform"], language), []).append(account)
    if automatic:
        available_languages = {language for _, language in destinations}
        for language in CLIP_LANGUAGES:
            if language not in available_languages and any(clip.get("language") == language for clip in clips):
                invalid.append(f"Для клипов {language.upper()} среди выбранных аккаунтов нет подходящей метки.")
    history = {platform: platform_history(db, platform) for platform in {site for site, _ in destinations}}
    for (platform, language), accounts in destinations.items():
        versions, unknown = history[platform]
        groups = {}
        for clip in clips:
            if language and clip.get("language") != language:
                continue
            try:
                path = Path(clip["file"]).resolve(strict=True)
                info = path.stat()
                if not path.is_file() or path.suffix.lower() != ".mp4" or not info.st_size:
                    raise PublishError("Нужен готовый MP4.")
                key = file_version(path, info.st_size, info.st_mtime_ns)
                if key in versions:
                    if key in unknown: uncertain += 1
                    else: skipped += 1
                    continue
                validate(clip, platform, info.st_size)
            except (OSError, PublishError) as err:
                invalid.append(f'{clip["title"]} · {platform}: {safe_error(err)}')
                continue
            prepared = {**clip,"file":str(path),"size":info.st_size,"modified_ms":key[2]}
            groups.setdefault(clip.get("project", ""), []).append(prepared)
            versions.add(key)
        if mixed:
            for pool in groups.values():
                random.shuffle(pool)
        calendars = {}
        schedule_slots = language_slots[language] if automatic else args["slots"]
        for account in accounts:
            occupied, tracked = plan_history(db, account)
            slots = iter(open_slots(schedule_slots, now, occupied))
            pick = movie_order(groups, now, tracked) if mixed else lambda _: groups[""].pop(0)
            calendars[account] = (slots, pick, next(slots, None), 0)
        while any(groups.values()):
            available = [account for account, calendar in calendars.items() if calendar[2] is not None]
            if not available:
                raise PublishError("Свободных дат до конца горизонта планирования не хватило. Выбери меньше клипов.")
            rank = lambda account: (calendars[account][3], calendars[account][2]["due"])
            first = min(map(rank, available))
            account = random.choice([account for account in available if rank(account) == first])
            slots, pick, slot, count = calendars[account]
            rows.append({**pick(slot), **slot, "account": account, "name": profiles[account]["name"],
                         "platform": platform, "require_language_tag": automatic})
            calendars[account] = (slots, pick, next(slots, None), count+1)
    if automatic:
        rows.sort(key=lambda row: row["due"])
    return {"plan":rows, "skipped":skipped, "uncertain":uncertain, "invalid":invalid}


def open_slots(slots, now, occupied):
    for slot in slots:
        if slot["due"] > now and not any(slot_conflicts(slot, due) for due in occupied):
            occupied.append(slot["due"])
            yield slot


def commit_batch(db, rows):
    with db:
        db.execute("BEGIN IMMEDIATE")
        profiles = plan_accounts(db, [row["account"] for row in rows])
        timings = {account:plan_history(db, account)[0] for account in profiles}
        versions_by_platform = {platform:platform_history(db, platform)[0]
                                for platform in {profile["platform"] for profile in profiles.values()}}
        for row in rows:
            account = row["account"]
            platform = profiles[account]["platform"]
            language = row.get("language", "")
            tag = profiles[account]["language"]
            if ((row.get("require_language_tag") and language not in CLIP_LANGUAGES)
                    or ((row.get("require_language_tag") or (tag and language)) and tag != language)):
                raise PublishError("Метка языка аккаунта изменилась. Построй расписание заново.")
            versions, occupied = versions_by_platform[platform], timings[account]
            path = Path(row["file"]).resolve(strict=True)
            info = path.stat()
            key = file_version(path, info.st_size, info.st_mtime_ns)
            if (not path.is_file() or path.suffix.lower() != ".mp4" or not info.st_size
                    or (row["size"],row["modified_ms"]) != key[1:]):
                raise PublishError("Один из файлов изменился. Построй расписание заново.")
            if (key in versions or row["due"] <= time.time()
                    or any(slot_conflicts(row, due) for due in occupied)):
                raise PublishError("Очередь изменилась или время уже прошло. Построй расписание заново.")
            validate(row, platform, info.st_size)
            insert_job(db, account, path, info, row, row["due"], method=profiles[account]["auth_method"])
            versions.add(key)
            occupied.append(row["due"])


@contextmanager
def dispatch_lock(directory):
    # Windows releases the byte-range lock even if a process or the machine crashes.
    with (directory/"dispatcher.lock").open("a+b") as lock:
        lock.seek(0)
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            yield False
            return
        try:
            yield True
        finally:
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)


def dispatch(db, directory):
    with dispatch_lock(directory) as owner:
        if not owner:
            return
        with db:
            db.execute("""UPDATE jobs SET state='processing' WHERE state='running'
                       AND tiktok_options<>'' AND length(remote)>0""")
            db.execute("UPDATE jobs SET state='unknown',detail='Загрузка была прервана. Проверь аккаунт.' WHERE state='running'")
            row = db.execute("""SELECT j.*, a.platform,a.credentials FROM jobs j JOIN accounts a ON a.id=j.account
                WHERE (j.state='waiting' AND j.due<=:now AND j.poll_after<=:now)
                       OR (j.state='processing' AND j.poll_after<=:now)
                ORDER BY j.due,j.id LIMIT 1""", {"now":int(time.time())}).fetchone()
            if not row:
                return
            db.execute("UPDATE jobs SET state='running' WHERE id=?", (row["id"],))
        remote = row["remote"]
        state = "failed"
        port = port_for(db, row["platform"])
        if port and not proxy_is_listening(port):
            with db:
                db.execute("UPDATE jobs SET state=?,detail=?,poll_after=? WHERE id=?",
                           (row["state"],f"Ожидаю локальный HTTP-прокси 127.0.0.1:{port}.",
                            int(time.time())+60,row["id"]))
            return
        try:
            if row["state"] == "waiting":
                info = Path(row["file"]).stat()
                if info.st_size != row["size"] or info.st_mtime_ns != row["modified"]:
                    raise PublishError("Файл изменился после планирования. Выбери клип заново.")
            creds = json.loads(protect(row["credentials"], decrypt=True))

            def remember(data):
                with db:
                    db.execute("UPDATE accounts SET credentials=? WHERE id=? AND credentials=?",
                        (protect(json.dumps(data).encode()), row["account"], row["credentials"]))

            # If transmission or local completion fails, require explicit reconciliation before retry.
            if row["platform"] == "RUTUBE Студия":
                detail = "Открой Студию, выбери нужный канал и загрузи MP4."
                state = "manual"
            else:
                job = dict(row)
                if job["source_url"]:
                    job["source_url"] = protect(job["source_url"], decrypt=True).decode()
                state = "unknown"
                with local_http_proxy(port):
                    detail, remote = upload(job, creds, remember)
                state = "accepted"
        except Processing as pending:
            state, remote = "processing", str(pending)
            detail = ("TikTok обрабатывает публикацию." if row["platform"] == "TikTok"
                      else "Meta обрабатывает файл. После обработки очередь опубликует Reels.")
        except Rejected as err:
            state, detail = "failed", safe_error(err)
        except Exception as err:
            detail = safe_error(err)
            if row["platform"] == "TikTok" and row["state"] == "processing" and remote:
                state = "processing"
        with db:
            db.execute("UPDATE jobs SET state=?,detail=?,remote=?,poll_after=? WHERE id=?",
                       (state,detail,remote,int(time.time()) + 60 if state=="processing" else 0,row["id"]))


def safe_error(err):
    if isinstance(err, PublishError):
        return str(err)
    if isinstance(err, FileNotFoundError):
        return "Файл не найден."
    if isinstance(err, sqlite3.IntegrityError):
        return "Такая загрузка уже есть в очереди или запись используется."
    return "Операция не завершена (" + type(err).__name__ + "). Проверь подключение, доступ и состояние аккаунта."


def run(directory, args):
    with closing(database(directory)) as db:
        return handle(db, directory, args)


def handle(db, directory, args):
    action = args["action"]
    if action == "preview_batch":
        return preview_batch(db, args)
    if action == "tiktok_creators":
        creators = {}
        for account in set(args["accounts"]):
            row = db.execute("SELECT credentials FROM accounts WHERE id=? AND platform='TikTok' AND auth_method=? AND length(credentials)>0",
                             (account,TIKTOK_DIRECT)).fetchone()
            if not row:
                raise PublishError("Аккаунт TikTok Direct Post отключён.")
            creds = json.loads(protect(row["credentials"], decrypt=True))
            with local_http_proxy(port_for(db, "TikTok")):
                if creds["expires"] <= time.time() + 120:
                    token_request("TikTok", creds, {"grant_type":"refresh_token", "refresh_token":creds["refresh_token"]})
                    with db:
                        db.execute("UPDATE accounts SET credentials=? WHERE id=? AND credentials=?",
                                   (protect(json.dumps(creds).encode()), account, row["credentials"]))
                creators[str(account)] = tiktok_creator(creds)
        return {"creators":creators}
    if action == "save_network":
        settings = validate_network(args["network"])
        with db:
            db.execute("INSERT INTO preferences VALUES('network',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value",
                       (json.dumps(settings),))
            db.execute("""UPDATE jobs SET poll_after=0,detail='' WHERE state IN ('waiting','processing')
                        AND detail LIKE 'Ожидаю локальный HTTP-прокси %'""")
    elif action == "test_proxy":
        settings = validate_network(args["network"])
        port = settings["port"]
        if not proxy_is_listening(port):
            return {"results":{"HTTP-прокси":f"На 127.0.0.1:{port} нет подключения. Запусти Happ и проверь его HTTP-порт."}}
        results = {}
        endpoints = {site: PROXY_TARGETS[site] for site in settings["platforms"]}
        if "Instagram Reels" in endpoints:
            endpoints["Instagram Login"] = INSTAGRAM
        with local_http_proxy(port):
            for site, endpoint in endpoints.items():
                try:
                    results[site], _ = request("GET", endpoint, check_only=True)
                except (OSError, PublishError) as error:
                    results[site] = safe_error(error)
        return {"results":results}
    elif action == "connect":
        platform = args["platform"]
        if platform not in PLATFORMS:
            raise PublishError("Неизвестная площадка.")
        creds = args["credentials"]
        if platform == "TikTok" and creds.get("auth_method") == TIKTOK_DIRECT and not creds.get("client"):
            saved = db.execute("SELECT credentials FROM accounts WHERE id=? AND platform='TikTok' AND length(credentials)>0",
                               (creds.get("client_account"),)).fetchone()
            if not saved:
                raise PublishError("Выбери сохранённое приложение TikTok или введи его ключи.")
            previous = json.loads(protect(saved["credentials"], decrypt=True))
            creds.update(client=previous["client"], secret=previous["secret"])
        port = port_for(db, platform)
        if port and not proxy_is_listening(port):
            raise PublishError(f"Локальный HTTP-прокси 127.0.0.1:{port} недоступен.")
        with local_http_proxy(port):
            remote, name = connect_account(platform, creds)
        method = creds.get("auth_method", "") if platform in ("Instagram Reels", "TikTok") else ""
        with db:
            db.execute("BEGIN IMMEDIATE")
            busy = db.execute("""SELECT 1 FROM accounts a JOIN jobs j ON j.account=a.id
                WHERE a.platform=? AND a.remote=? AND a.auth_method<>?
                AND j.state IN ('waiting','running','processing')""", (platform, remote, method)).fetchone()
            if busy:
                raise PublishError("Сначала заверши или отмени задания этого профиля, затем смени способ подключения.")
            db.execute("""INSERT INTO accounts(platform,remote,name,credentials,auth_method) VALUES(?,?,?,?,?)
                ON CONFLICT(platform,remote) DO UPDATE SET name=excluded.name,credentials=excluded.credentials,
                    auth_method=excluded.auth_method""",
                (platform, remote, name, protect(json.dumps(creds).encode()), method))
    elif action == "disconnect":
        with db:
            changed = db.execute("""UPDATE accounts SET credentials=X'' WHERE id=? AND length(credentials)>0
                AND NOT EXISTS(SELECT 1 FROM jobs WHERE account=accounts.id AND state IN ('waiting','running','processing'))""",
                (args["id"],)).rowcount
            if not changed:
                raise PublishError("Сначала отмени ожидающие загрузки аккаунта и дождись активной.")
    elif action == "set_account_language":
        language = args["language"]
        if language not in ("", *CLIP_LANGUAGES):
            raise PublishError("Выбери метку RU, EN или «Без метки».")
        with db:
            if not db.execute("UPDATE accounts SET language=? WHERE id=? AND length(credentials)>0",
                              (language, args["id"])).rowcount:
                raise PublishError("Аккаунт уже отключён.")
    elif action == "schedule":
        schedule(db,args)
    elif action == "commit_batch":
        commit_batch(db, args["rows"])
    elif action == "confirm_manual":
        with db:
            if not db.execute("""UPDATE jobs SET state='accepted',detail='Загрузку подтвердил пользователь'
                    WHERE id=? AND state='manual'""",(args["id"],)).rowcount:
                raise PublishError("Состояние задания уже изменилось.")
    elif action == "cancel":
        with db:
            if not db.execute("UPDATE jobs SET state='cancelled' WHERE id=? AND state IN ('waiting','manual')",(args["id"],)).rowcount:
                raise PublishError("Задание уже покинуло очередь.")
    elif action == "move":
        with db:
            if not db.execute("UPDATE jobs SET due=?,poll_after=0 WHERE id=? AND state='waiting'",
                              (int(args["due"]),args["id"])).rowcount:
                raise PublishError("Перенести можно только ожидающее задание.")
    elif action == "tick":
        dispatch(db,directory)
    elif action != "list":
        raise PublishError("Неизвестная команда.")
    return snapshot(db)


if __name__ == "__main__":
    try:
        data = run(Path(sys.argv[1]), json.loads(sys.stdin.buffer.read()))
        response = {"ok":True, **data}
    except Exception as error:
        response = {"ok":False, "error":safe_error(error)}
    sys.stdout.buffer.write(json.dumps(response,ensure_ascii=False).encode("utf-8"))
