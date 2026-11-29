"""Queue and direct-upload contracts. All network operations are replaced locally."""
import json
import base64
import hashlib
import http.client
import sqlite3
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch
from urllib.parse import parse_qs, urlencode, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import publish_platforms as platforms
import publish_queue as queue


class QueueTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.clip = self.root / "Тест.mp4"
        self.clip.write_bytes(b"sample")
        self.due = int(time.time()) + 600
        self.request = dict(file=str(self.clip), due=self.due, title="Название", caption="Описание", privacy="private")

    def run_action(self, action, **args):
        return queue.run(self.root, dict(action=action, **args))

    def account(self, platform, remote):
        with patch.object(queue, "connect_account", return_value=(remote,remote)):
            accounts = self.run_action("connect", platform=platform, credentials={"token":"dummy-secret"})["accounts"]
        return next(a["id"] for a in accounts if a["name"]==remote)

    def schedule(self, *ids, **options):
        return self.run_action("schedule", accounts=ids, **{**self.request, **options})["jobs"]

    def tick(self, now=None):
        with patch.object(queue.time, "time", return_value=now or self.due):
            return self.run_action("tick")["jobs"]

    def test_multiple_accounts_atomic_duplicates_and_move(self):
        a, b = self.account("YouTube","канал А"), self.account("YouTube","канал Б")
        first = self.schedule(b)[0]
        with self.assertRaises(sqlite3.IntegrityError):
            self.schedule(a,b)
        self.assertEqual(len(self.run_action("list")["jobs"]), 1)
        self.run_action("move", id=first["id"], due=self.due+10)
        self.schedule(a,b)
        self.assertEqual(len(self.run_action("list")["jobs"]), 3)
        with self.assertRaises(queue.PublishError):
            self.run_action("disconnect", id=a)

    def test_tiktok_direct_consent_status_and_restart(self):
        settings = dict(auth_method=platforms.TIKTOK_DIRECT, client="app", secret="local",
                        access_token="test", expires=self.due + 1000)
        with patch.object(queue, "connect_account", return_value=("id", "channel")):
            account = self.run_action("connect", platform="TikTok", credentials=settings)["accounts"][0]["id"]
        creator = dict(privacy_level_options=["SELF_ONLY"], max_video_post_duration_sec=60,
                       comment_disabled=False, duet_disabled=True, stitch_disabled=True)
        with patch.object(queue, "tiktok_creator", return_value=creator):
            self.assertEqual(self.run_action("tiktok_creators", accounts=[account])["creators"][str(account)], creator)
        info = self.clip.stat()
        options = dict(consent=True, privacy_level="SELF_ONLY", duration_ms=3000, size=info.st_size,
                       modified_ms=info.st_mtime_ns // 1000000, caption="Edited", comment=True, duet=False,
                       stitch=False, brand_content_toggle=False, brand_organic_toggle=False)
        with self.assertRaises(queue.PublishError):
            self.schedule(account)
        with self.assertRaises(queue.PublishError):
            self.schedule(account, direct_posts={str(account):dict(options, size=12345)})
        self.schedule(account, direct_posts={str(account):options})
        calls = []
        def request(method, url, **args):
            calls.append((method, url))
            if url.endswith("creator_info/query/"):
                data = creator
            elif url.endswith("/video/init/"):
                self.assertNotIn("/inbox/", url)
                self.assertEqual(args["document"]["post_info"], dict(title="Edited", privacy_level="SELF_ONLY",
                    disable_comment=False, disable_duet=True, disable_stitch=True,
                    brand_content_toggle=False, brand_organic_toggle=False))
                data = dict(upload_url="https://upload.example/test", publish_id="confirmed-id")
            elif method == "PUT":
                self.assertEqual(args["body"], b"sample")
                return {}, {}
            else:
                self.assertTrue(url.endswith("/status/fetch/"))
                self.assertEqual(args["document"]["publish_id"], "confirmed-id")
                data = {"status":"PUBLISH_COMPLETE"}
            return {"error":{"code":"ok"}, "data":data}, {}
        with patch.object(platforms, "request", side_effect=request):
            self.assertEqual(self.tick()[0]["state"], "processing")
            self.clip.unlink()
            with closing(queue.database(self.root)) as db, db:
                db.execute("UPDATE jobs SET state='running'")  # Interrupted while checking the receipt.
            self.assertEqual(self.tick(self.due + 61)[0]["state"], "accepted")
        self.assertEqual(len(calls), 4)

    def test_tiktok_mode_change_reuses_app_credentials_only(self):
        with patch.object(queue, "connect_account", return_value=("id", "channel")) as auth:
            settings = dict(client="app", secret="local", access_token="old")
            account = self.run_action("connect", platform="TikTok", credentials=settings)["accounts"][0]["id"]
            job = self.schedule(account)[0]
            def reconnect():
                return self.run_action("connect", platform="TikTok", credentials=dict(
                    auth_method=platforms.TIKTOK_DIRECT, client_account=account))
            with self.assertRaises(queue.PublishError):
                reconnect()
            self.run_action("cancel", id=job["id"])
            profile = reconnect()["accounts"][0]
            self.assertEqual(profile["auth_method"], platforms.TIKTOK_DIRECT)
            credentials = auth.call_args.args[1]
            self.assertEqual(credentials["client"], "app")
            self.assertEqual(credentials["secret"], "local")
            self.assertNotIn("access_token", credentials)

    def test_manual_schedule_and_move_can_send_at_or_before_now(self):
        account = self.account("TikTok", "test")
        minute = (self.due // 60) * 60
        now = minute + 40
        with patch.object(queue.time, "time", return_value=now):
            self.schedule(account, due=minute)  # The current minute in the date field.
            self.schedule(account, due=now)
            self.schedule(account, due=minute-60)
            future = next(job for job in self.schedule(account, due=now+60) if job["due"]==now+60)

        with patch.object(queue, "upload", return_value=("Принято", "example")) as upload:
            for _ in range(4):
                jobs = self.tick(now)
            self.assertEqual(upload.call_count, 3)
            self.assertEqual([job["id"] for job in jobs if job["state"]=="waiting"], [future["id"]])
            with patch.object(queue.time, "time", return_value=now):
                self.run_action("move", id=future["id"], due=minute)
            self.assertTrue(all(job["state"]=="accepted" for job in self.tick(now)))
            self.assertEqual(upload.call_count, 4)

    def test_restart_dispatch_once_and_uncertain_response(self):
        a, b = self.account("YouTube","a"), self.account("Telegram","b")
        self.schedule(a,b)
        with patch.object(queue, "upload", side_effect=[("Принято", "123"),TimeoutError()]) as upload:
            self.tick(self.due-1)
            upload.assert_not_called()
            with queue.dispatch_lock(self.root):
                self.tick()
                upload.assert_not_called()
            self.tick()
            self.tick()
            jobs = self.tick()
            self.assertEqual(upload.call_count, 2)
            self.assertEqual({j["state"] for j in jobs},{"accepted","unknown"})
        with closing(queue.database(self.root)) as db, db:
            db.execute("UPDATE jobs SET state='running' WHERE state='unknown'")
        with patch.object(queue, "upload") as upload:
            self.assertIn("unknown",[j["state"] for j in self.tick()])
            upload.assert_not_called()

    def test_encryption_manual_and_files(self):
        a = self.account("RUTUBE Студия","123")
        self.assertNotIn(b"dummy-secret", (self.root/"publications.sqlite3").read_bytes())
        self.schedule(a)
        with patch.object(queue, "upload") as upload:
            job = self.tick()[0]
            self.assertEqual(job["state"], "manual")
            upload.assert_not_called()
        self.run_action("confirm_manual", id=job["id"])
        self.assertEqual(self.run_action("disconnect",id=a)["accounts"], [])
        self.assertEqual(self.account("RUTUBE Студия","123"),a)
        job = self.schedule(a, due=self.due+20)[0]
        self.run_action("cancel",id=job["id"])
        self.schedule(a, due=self.due+30)
        self.clip.write_bytes(b"different file")
        self.assertIn("failed", [j["state"] for j in self.tick(self.due+30)])

    def test_instagram_processing_survives_restart(self):
        a = self.account("Instagram Reels","creator")
        self.schedule(a)
        with patch.object(queue, "upload", side_effect=[platforms.Processing("998"), ("Reels опубликован","123")]) as upload:
            received = self.tick()[0]
            self.assertEqual((received["state"],received["remote"]),("processing","998"))
            self.clip.unlink()  # Meta already has the bytes.
            self.tick(self.due+59)
            done = self.tick(self.due+60)[0]
            self.assertEqual(upload.call_count,2)
            self.assertEqual(upload.call_args.args[0]["remote"],"998")
            self.assertEqual(done["remote"],"123")

    def test_instagram_login_connects_and_publishes_hosted_reel(self):
        credential = {"token": "dummy-secret", "auth_method": platforms.INSTAGRAM_LOGIN}
        profile = {"data": [{"id": "999", "user_id": "987", "username": "creator"}]}
        with patch.object(platforms.time, "time", return_value=self.due - 86401), \
                patch.object(platforms, "request", side_effect=[(profile, {}), ({"data": []}, {})]) as request:
            account = self.run_action("connect", platform="Instagram Reels", credentials=credential)["accounts"][0]
            self.assertEqual(account["name"], "@creator")
            self.assertEqual(account["auth_method"], platforms.INSTAGRAM_LOGIN)
            self.assertTrue(request.call_args_list[0].args[1].startswith(platforms.INSTAGRAM + "me?"))
            self.assertTrue(request.call_args.args[1].startswith(platforms.INSTAGRAM + "987/content_publishing_limit"))
        with self.assertRaisesRegex(queue.PublishError, "HTTPS"):
            self.schedule(account["id"])
        url = "https://example.test/clip.mp4?signature=sample-secret"
        self.schedule(account["id"], source_url=url)
        self.assertNotIn(b"sample-secret", (self.root / "publications.sqlite3").read_bytes())
        with patch.object(queue, "connect_account", return_value=("987", "@creator")):
            with self.assertRaisesRegex(queue.PublishError, "смени способ"):
                self.run_action("connect", platform="Instagram Reels", credentials={"token": "page-token"})
        responses = [({"access_token": "renewed-token", "expires_in": 5184000}, {}), ({"id": "998"}, {}),
                     ({"status_code": "FINISHED"}, {}), ({"id": "123"}, {})]
        with patch.object(platforms, "request", side_effect=responses) as request:
            self.assertEqual(self.tick()[0]["state"], "processing")
            self.assertEqual(request.call_args.kwargs["document"]["video_url"], url)
            self.assertNotIn("upload_type", request.call_args.kwargs["document"])
            done = self.tick(self.due + 60)[0]
            self.assertEqual((done["state"], done["remote"]), ("accepted", "123"))
            refresh, *publishing = request.call_args_list
            self.assertEqual(urlsplit(refresh.args[1]).path, "/refresh_access_token")
            self.assertEqual(parse_qs(urlsplit(refresh.args[1]).query)["grant_type"], ["ig_refresh_token"])
            self.assertEqual([call.args[1] for call in publishing],
                             [platforms.INSTAGRAM + "987/media", platforms.INSTAGRAM + "998?fields=status_code",
                              platforms.INSTAGRAM + "987/media_publish"])
            self.assertEqual(publishing[1].kwargs["headers"]["Authorization"], "Bearer renewed-token")

    def test_existing_instagram_credentials_use_facebook_after_migration(self):
        with closing(sqlite3.connect(self.root / "publications.sqlite3")) as db, db:
            db.execute("""CREATE TABLE accounts (id INTEGER PRIMARY KEY, platform TEXT NOT NULL,
                remote TEXT NOT NULL, name TEXT NOT NULL, credentials BLOB NOT NULL, UNIQUE(platform,remote))""")
            creds = platforms.protect(b'{"token":"page-token","ig_id":"987"}')
            db.execute("INSERT INTO accounts VALUES(1, 'Instagram Reels', '987', '@creator', ?)", (creds,))
        account = self.run_action("list")["accounts"][0]
        self.assertEqual(account["auth_method"], "")
        self.schedule(account["id"])
        responses = [({"id": "998", "uri": "https://rupload.facebook.com/ig-api-upload/v24.0/998"}, {}),
                     ({"success": True}, {})]
        with patch.object(platforms, "request", side_effect=responses) as request:
            self.assertEqual(self.tick()[0]["state"], "processing")
            creation = request.call_args_list[0]
            self.assertEqual(creation.args[1], platforms.META + "987/media")
            self.assertEqual(creation.kwargs["document"]["upload_type"], "resumable")
            self.assertEqual(request.call_args.kwargs["headers"]["Authorization"], "OAuth page-token")

    def test_partner_url_stays_with_its_job(self):
        a = self.account("RUTUBE API","123")
        with self.assertRaises(queue.PublishError):
            self.schedule(a)
        url = "https://example.invalid/test.mp4?signature=test-secret"
        self.schedule(a,source_url=url)
        self.assertNotIn(b"test-secret", (self.root/"publications.sqlite3").read_bytes())
        with patch.object(queue, "upload", return_value=("Принято","123")) as upload:
            self.tick()
            self.assertEqual(upload.call_args.args[0]["source_url"],url)

    def test_batch_fills_separate_account_calendars_and_commits_atomically(self):
        yt = self.account("YouTube", "a")
        tg = self.account("Telegram", "b")
        self.schedule(yt)
        self.schedule(tg, due=self.due+20)
        with closing(queue.database(self.root)) as db, db:
            db.execute("UPDATE jobs SET state='accepted' WHERE account=?", (yt,))
            db.execute("UPDATE jobs SET state='unknown',due=? WHERE account=?", (self.due-86400,tg))
        second = self.root/"second.mp4"
        second.write_bytes(b"second")
        third = self.root/"third.mp4"
        third.write_bytes(b"third")
        slot = dict(due=self.due+30, start=self.due-30, end=self.due+400)
        tomorrow = {key:value+86400 for key,value in slot.items()}
        following = {key:value+86400 for key,value in tomorrow.items()}
        clips = [dict(self.request, score=100), dict(self.request,file=str(second),score=70),
                 dict(self.request,file=str(third),score=90)]
        plan = self.run_action("preview_batch", clips=clips, accounts=[yt,tg], slots=[slot,tomorrow,following])
        self.assertEqual((plan["skipped"],plan["uncertain"]),(1,1))
        rows = plan["plan"]
        self.assertEqual([(r["account"],Path(r["file"]).name,r["due"]) for r in rows],[
            (yt,"third.mp4",tomorrow["due"]), (yt,"second.mp4",tomorrow["due"] + 86400),
            (tg,"third.mp4",slot["due"]), (tg,"second.mp4",tomorrow["due"])])
        self.schedule(tg,file=str(third),due=slot["due"]+1)
        with self.assertRaises(queue.PublishError):
            self.run_action("commit_batch",rows=rows)
        self.assertEqual(len(self.run_action("list")["jobs"]),3)
        result = self.run_action("commit_batch",rows=rows[:2])
        self.assertEqual(len(result["jobs"]),5)
        with self.assertRaises(queue.PublishError):
            self.run_action("commit_batch",rows=rows[:2])

    def test_batch_allows_multiple_daily_slots_and_alternates_movies(self):
        account = self.account("YouTube", "channel")
        first, second = self.root/"film_a", self.root/"film_b"
        clips = []
        for project, count in [(first,3),(second,2)]:
            project.mkdir()
            for number in range(count):
                path = project/f"clip_{number}.mp4"
                path.write_bytes(b"video")
                clips.append(dict(self.request, file=str(path), project=str(project)))
        # A manual time in the same queue blocks nearby slots even when its
        # start time is off the grid. The 18:00 slot remains two hours away.
        step = 2*3600
        self.schedule(account, file=clips[0]["file"], due=self.due+step-300)
        choices = [dict(due=self.due+i*step,interval=step) for i in range(7)]
        plan = self.run_action("preview_batch", clips=clips, accounts=[account], slots=choices)
        self.assertEqual(plan["skipped"],1)
        rows = plan["plan"]
        self.assertEqual([r["project"] for r in rows],[str(second),str(first)]*2)
        self.assertEqual([r["due"] for r in rows],[slot["due"] for slot in choices[2:6]])
        self.assertEqual(len(self.run_action("commit_batch", rows=rows)["jobs"]), 5)

    def test_batch_assigns_each_file_once_per_platform(self):
        yt_a = self.account("YouTube", "channel a")
        yt_b = self.account("YouTube", "channel b")
        yt_existing = self.account("YouTube", "unselected channel")
        telegram = self.account("Telegram", "channel")
        self.schedule(yt_existing)
        with closing(queue.database(self.root)) as db, db:
            db.execute("UPDATE jobs SET state='accepted'")
        self.run_action("disconnect", id=yt_existing)
        clips = [dict(self.request, project=str(self.root))]
        for name in ("second.mp4", "third.mp4"):
            path = self.root / name
            path.write_bytes(b"clip")
            clips.append(dict(self.request, file=str(path), project=str(self.root)))
        timing = [dict(due=self.due+i*7200, interval=7200) for i in range(4)]
        plan = self.run_action("preview_batch", clips=clips, accounts=[yt_a, yt_b, telegram], slots=timing)
        self.assertEqual(plan["skipped"], 1)
        youtube = [r for r in plan["plan"] if r["platform"]=="YouTube"]
        self.assertCountEqual([r["account"] for r in youtube], [yt_a, yt_b])
        self.assertCountEqual([Path(r["file"]).name for r in youtube], ["second.mp4", "third.mp4"])
        self.assertEqual({r["due"] for r in youtube}, {self.due})
        self.assertEqual(len([r for r in plan["plan"] if r["platform"]=="Telegram"]), 3)
        self.schedule(youtube[0]["account"], file=youtube[1]["file"], due=self.due+86400)
        with self.assertRaises(queue.PublishError):
            self.run_action("commit_batch", rows=plan["plan"])
        self.assertEqual(len(self.run_action("list")["jobs"]), 2)

    def test_automatic_batch_routes_each_language_and_rechecks_tags(self):
        ru = self.account("YouTube", "Russian")
        en = self.account("YouTube", "English")
        untagged = self.account("YouTube", "Untagged")
        self.run_action("set_account_language", id=ru, language="ru")
        self.run_action("set_account_language", id=en, language="en")
        self.assertEqual(self.account("YouTube", "English"), en)
        tags = {account["id"]: account["language"] for account in self.run_action("list")["accounts"]}
        self.assertEqual(tags, {ru: "ru", en: "en", untagged: ""})

        english_file = self.root / "english.mp4"
        english_file.write_bytes(b"english")
        clips = [dict(self.request, language="ru"), dict(self.request, language="en", file=str(english_file))]
        calendars = {"ru": [dict(due=self.due, interval=7200)],
                     "en": [dict(due=self.due+3600, interval=7200)]}
        preview = self.run_action("preview_batch", accounts=[ru, en, untagged],
                                  clips=clips, slots_by_language=calendars)
        rows = preview["plan"]
        self.assertEqual([(row["language"], row["account"], row["due"]) for row in rows],
                         [("ru", ru, self.due), ("en", en, self.due+3600)])

        self.run_action("set_account_language", id=en, language="")
        with self.assertRaisesRegex(queue.PublishError, "Метка языка"):
            self.run_action("commit_batch", rows=rows)
        self.assertEqual(self.run_action("list")["jobs"], [])
        partial = self.run_action("preview_batch", accounts=[ru, en, untagged],
                                  clips=clips, slots_by_language=calendars)
        self.assertEqual([row["account"] for row in partial["plan"]], [ru])
        self.assertIn("EN", partial["invalid"][0])
        self.run_action("set_account_language", id=en, language="en")
        result = self.run_action("commit_batch", rows=rows)
        self.assertCountEqual([(job["name"], Path(job["file"]).name) for job in result["jobs"]],
                              [("Russian", self.clip.name), ("English", english_file.name)])
        repeated = self.run_action("preview_batch", accounts=[ru, en, untagged],
                                   clips=clips, slots_by_language=calendars)
        self.assertEqual((repeated["plan"], repeated["skipped"]), ([], 2))

    def test_proxy_route_is_scoped_and_missing_proxy_keeps_job_in_queue(self):
        yt = self.account("YouTube", "channel")
        vk = self.account("ВКонтакте", "profile")
        self.schedule(yt, vk)
        config = {"enabled":True, "port":10809, "platforms":["YouTube","Instagram Reels"]}
        self.assertEqual(self.run_action("save_network", network=config)["network"],config)
        port_by_site = {}
        def route(job, credentials, remember):
            port_by_site[job["platform"]] = platforms.proxy_port.get()
            return "Принято", "123"
        with patch.object(queue,"proxy_is_listening",return_value=False), patch.object(queue,"upload",side_effect=route):
            self.tick()
            self.tick()
            jobs = self.tick()
            self.assertEqual(port_by_site,{"ВКонтакте":0})
            waiting = next(j for j in jobs if j["platform"]=="YouTube")
            self.assertEqual((waiting["state"],waiting["poll_after"]),("waiting",self.due+60))
        with patch.object(queue,"proxy_is_listening",return_value=True), patch.object(queue,"upload",side_effect=route):
            self.tick(self.due+59)
            self.assertNotIn("YouTube",port_by_site)
            self.tick(self.due+60)
            self.assertEqual(port_by_site["YouTube"],10809)
        self.assertEqual(platforms.proxy_port.get(),0)

    def test_https_tunnels_to_the_platform_through_loopback(self):
        with patch.object(http.client,"HTTPSConnection") as make:
            connection = make.return_value
            connection.getresponse.return_value.status = 204
            with platforms.local_http_proxy(10809):
                self.assertEqual(platforms.request("GET", "https://www.example.test/test", check_only=True)[0],204)
            make.assert_called_once_with("127.0.0.1",10809,timeout=12)
            connection.set_tunnel.assert_called_once_with("www.example.test",443)
            connection.request.assert_called_once()

    def test_platform_payloads(self):
        job = dict(self.request,remote="",source_url="https://example.invalid/clip")
        creds = dict(token="42:abc",channel="-123",ig_id="987",access_token="dummy",expires=self.due+500)
        scenarios = {
            "YouTube": [({},{"location":"https://www.googleapis.com/session"}),({"id":"1"},{})],
            "TikTok": [({"error":{"code":"ok"},"data":{"publish_id":"2","upload_url":"https://example.invalid/upload"}},{}),({},{})],
            "ВКонтакте": [({"response":{"upload_url":"https://example.invalid/upload","owner_id":12}},{}),({"video_id":3},{})],
            "Telegram": [({"ok":True,"result":{"message_id":4}},{})],
            "RUTUBE API": [({"video_id":"5"},{})],
            "Instagram Reels": [({"id":"6","uri":"https://rupload.facebook.com/ig-api-upload/v24.0/6"},{}),({"success":True},{})],
        }
        for platform, responses in scenarios.items():
            with self.subTest(platform=platform):
                calls = []
                def respond(method, url, **kwargs):
                    body = kwargs.get("body")
                    if hasattr(body,"read"):
                        body = body.read()
                    elif body is not None and not isinstance(body,bytes):
                        body = b"".join(body)
                    calls.append((method,url,kwargs,body))
                    return responses[len(calls)-1]
                with patch.object(platforms, "request", side_effect=respond):
                    if platform=="Instagram Reels":
                        with self.assertRaises(platforms.Processing):
                            platforms.upload(dict(job,platform=platform),creds,lambda _:None)
                    else:
                        _, remote = platforms.upload(dict(job,platform=platform),creds,lambda _:None)
                        self.assertTrue(remote)
                if platform=="RUTUBE API":
                    self.assertEqual(calls[-1][2]["document"]["url"],job["source_url"])
                else:
                    self.assertIn(b"sample",calls[-1][3])
                if platform=="TikTok":
                    self.assertEqual(calls[-1][2]["headers"]["Content-Range"],"bytes 0-5/6")
                    self.assertIn("/inbox/",calls[0][1])
        with patch.object(platforms, "request", side_effect=[({"status_code":"FINISHED"},{}),({"id":"reel"}, {})]) as request:
            _, remote = platforms.upload(dict(job,platform="Instagram Reels",remote="6"),creds,lambda _:None)
            self.assertEqual((request.call_args.kwargs["document"],remote),({"creation_id":"6"},"reel"))

    def test_tiktok_single_part_declares_the_whole_file_size(self):
        size = 24_465_871
        with self.clip.open("wb") as file:
            file.truncate(size)
        job = dict(self.request, platform="TikTok", size=size)
        creds = dict(access_token="dummy", expires=self.due+500)
        with patch.object(platforms, "request", side_effect=[
            ({"error": {"code": "ok"}, "data": {
                "publish_id": "2", "upload_url": "https://example.invalid/upload"}}, {}),
            ({}, {}),
        ]) as request:
            _, remote = platforms.upload(job, creds, lambda _: None)
        init, transfer = request.call_args_list
        self.assertEqual(init.kwargs["document"]["source_info"], {
            "source": "FILE_UPLOAD", "video_size": size, "chunk_size": size, "total_chunk_count": 1,
        })
        self.assertEqual(transfer.kwargs["headers"]["Content-Range"], f"bytes 0-{size - 1}/{size}")
        self.assertEqual(len(transfer.kwargs["body"]), size)
        self.assertEqual(remote, "2")

    def test_youtube_private_upload_over_loopback(self):
        # The browser and the Google endpoints are local fixtures. The real OAuth
        # callback, HTTP serialization, token refresh, DPAPI and queue all run.
        received = []
        class GoogleHandler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def handle_api(self):
                length = int(self.headers.get("Content-Length", 0))
                body = self.rfile.read(length)
                received.append((self.command, self.path, self.headers, body))
                route = urlsplit(self.path).path
                status, headers = 200, {}
                if route == "/token":
                    is_refresh = parse_qs(body.decode())["grant_type"] == ["refresh_token"]
                    payload = {"access_token":"renewed" if is_refresh else "initial", "expires_in":3600 if is_refresh else 30}
                    if not is_refresh:
                        payload["refresh_token"] = "offline-access"
                elif route == "/youtube/v3/channels":
                    payload = {"items":[{"id":"channel-1","snippet":{"title":"Тестовый канал"}}]}
                elif route == "/upload/youtube/v3/videos":
                    headers["Location"] = "https://www.googleapis.com/session/1"
                    payload = {}
                elif route == "/session/1" and self.headers.get("Authorization") == "Bearer renewed":
                    status, payload = 201, {"id":"video-1"}
                else:
                    status, payload = 401, {"error":{"code":401}}
                self.send_response(status)
                for key, value in headers.items():
                    self.send_header(key,value)
                self.end_headers()
                self.wfile.write(json.dumps(payload).encode())

            do_GET = do_POST = do_PUT = handle_api

        def return_to_clipper(url):
            address = urlsplit(url)
            self.assertEqual(address.hostname, "accounts.google.com")
            params = parse_qs(address.query)
            redirect = urlsplit(params["redirect_uri"][0])
            self.assertEqual(redirect.hostname, "127.0.0.1")
            query = urlencode({"state":params["state"][0],"code":"fixture-code"})
            with closing(http.client.HTTPConnection(redirect.hostname, redirect.port, timeout=5)) as client:
                client.request("GET", redirect.path + "?" + query)
                self.assertEqual(client.getresponse().status, 200)
            return params

        with ThreadingHTTPServer(("127.0.0.1",0), GoogleHandler) as server, ThreadPoolExecutor(1) as browser:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            def local_connection(host, port, timeout):
                self.assertIn(host, ("oauth2.googleapis.com","www.googleapis.com"))
                return http.client.HTTPConnection(*server.server_address, timeout=5)
            try:
                with patch.object(platforms.webbrowser, "open", side_effect=lambda url: browser.submit(return_to_clipper,url)) as launch, \
                     patch.object(http.client, "HTTPSConnection", side_effect=local_connection):
                    accounts = self.run_action("connect", platform="YouTube", credentials={"client":"fixture","secret":"fixture"})["accounts"]
                    self.assertEqual(accounts[0]["name"], "Тестовый канал")
                    self.schedule(accounts[0]["id"])
                    self.assertEqual(self.tick()[0]["state"], "accepted")
                    self.assertEqual(self.tick()[0]["remote"], "video-1")
                    params = parse_qs(urlsplit(launch.call_args.args[0]).query)
            finally:
                server.shutdown()
                thread.join()
        self.assertEqual([entry[0] for entry in received], ["POST","GET","POST","POST","PUT"])
        verifier = parse_qs(received[0][3].decode())["code_verifier"][0]
        challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).decode().rstrip("=")
        self.assertEqual(params["code_challenge"],[challenge])
        self.assertEqual(parse_qs(received[2][3].decode())["refresh_token"],["offline-access"])
        self.assertEqual(received[1][2]["Authorization"], "Bearer initial")
        self.assertEqual(received[3][2]["Authorization"], "Bearer renewed")
        self.assertEqual(json.loads(received[3][3])["status"]["privacyStatus"], "private")
        self.assertEqual(received[4][2]["Content-Type"], "video/mp4")
        self.assertEqual(received[4][3], self.clip.read_bytes())


if __name__ == "__main__":
    unittest.main()
