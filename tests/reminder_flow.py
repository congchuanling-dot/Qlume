"""只在流水线的模拟 LLM 中构造工具调用，实际识别走普通对话模型。"""
from datetime import date, timedelta
import json
from contextlib import closing
import sqlite3
import time


def model_reply(messages, names, delta, question):
    last = messages[-1]
    active = last["role"] == "tool" and last["tool_call_id"].startswith("timer-")
    if active:
        assert [n for n in names if n != "reply_with_voice"] == ["manage_reminder"], names
        source = next(m["content"] for m in reversed(messages) if m["role"] == "user")
        text = source.split("【当前问题】\n")[-1].strip()
    elif last["role"] == "user" and isinstance(last["content"], str):
        text = question.strip()
    else:
        return False

    def call(action, **fields):
        assert "manage_reminder" in names
        arguments = json.dumps(dict(action=action, source=text, **fields), ensure_ascii=False)
        delta(tool_calls=[dict(index=0, id="timer-" + action,
                               function=dict(name="manage_reminder", arguments=arguments))])

    create = {
        "我先趴一会儿，过一秒叫醒我": ("起床", "醒醒，别睡过头啦。", 1, "好，一秒后喊你。"),
        "一小时后该出发了，到时候喊我一声": ("出发", "该出发啦。", 3600, "好，一小时后叫你出发。"),
        "1小时后提醒我重启后检查": ("重启后检查", "去看看重启后的情况吧。", 3600, "一小时后我叫你检查。"),
        "俩小时以后喊我做临时任务": ("临时任务", "该做临时任务啦。", 7200, "行，俩小时后叫你。"),
        "半个钟头后叫我喝水": ("喝水", "起来喝口水吧。", 1800, "半小时后喊你喝水。"),
        "明天八点一刻吧": ("出门", "该出门啦。", None, "好，明早八点一刻叫你出门。"),
    }
    if text in create:
        task, notification, delay, response = create[text]
        if active:
            if "暂停" in question:
                delta(content="提醒这会儿关着，没设上。")
            else:
                assert "创建成功" in question and task in question, question
                delta(content=response)
        elif delay:
            call("create", task=task, notification=notification, delay_seconds=delay)
        else:
            assert "明早出门" in str(messages[:-1]) and "几点" in str(messages[:-1])
            call("create", task=task, notification=notification,
                 local_time=f"{date.today() + timedelta(days=1)} 08:15:00")
    elif text == "明早出门记得叫我":
        if active:
            assert "没有改动" in question
            delta(content="明早几点喊你出门？")
        else:
            call("clarify")
    elif text in {"我的提醒", "出发那个往后挪十分钟", "出门那条不用了", "出发的那个不用叫了"}:
        if not active:
            call("list")
        elif "没有待发提醒" in question:
            delta(content="这边还没要叫你的事。")
        elif "取消成功" in question:
            delta(content="行，那我就不叫你了。")
        elif "改期成功" in question:
            delta(content="那就晚十分钟叫你。")
        else:
            items = json.loads(question.splitlines()[-1])
            if text == "我的提醒":
                delta(content="还有" + "、".join(item["task"] for item in items) + "。")
            else:
                task = "出门" if "出门" in text else "出发"
                target = next(i for i in items if i["task"] == task)
                if "往后" in text:
                    call("reschedule", id=target["id"], shift_seconds=600, notification="出门吧，别迟到啦。")
                else:
                    call("cancel", id=target["id"])
    elif text == "他说十分钟后提醒我喝水，这句话怎么翻译":
        assert "manage_reminder" in names and not active
        delta(content="He said he would remind me to drink water in ten minutes.")
    elif text == "我明天早上七点得走，别给我设提醒":
        assert not active
        delta(content="嗯，那你今晚早点睡。")
    else:
        return False
    return True


def exercise(check, receive, database):
    def jobs():
        with closing(sqlite3.connect(database)) as db:
            return db.execute("SELECT group_id,due,content,notification FROM reminders "
                              "WHERE state='pending' ORDER BY due").fetchall()

    check("他说十分钟后提醒我喝水，这句话怎么翻译", "He said")
    check("我明天早上七点得走，别给我设提醒", "今晚早点睡")
    assert not jobs()
    check("我先趴一会儿，过一秒叫醒我", "一秒后喊你", group=True)
    assert receive("别睡过头") == "醒醒，别睡过头啦。"
    check("明早出门记得叫我", "明早几点", group=True)
    assert not jobs()
    time.sleep(0.1)
    check("明天八点一刻吧", "明早八点一刻叫你出门", group=True, at=False)
    assert len(jobs()) == 1 and jobs()[0][0] == 321
    assert time.strftime("%H:%M", time.localtime(jobs()[0][1])) == "08:15"
    check("出门那条不用了", "不叫你了", group=True)
    check("一小时后该出发了，到时候喊我一声", "一小时后叫你出发")
    before = jobs()
    assert len(before) == 1 and before[0][2:] == ("出发", "该出发啦。")
    check("出发的那个不用叫了", "还没要叫你的事", user=32)
    assert jobs() == before
    check("出发那个往后挪十分钟", "晚十分钟")
    assert jobs()[0][1] == before[0][1] + 600
    check("出发的那个不用叫了", "不叫你了")
    assert not jobs()
    check("1小时后提醒我重启后检查", "一小时后我叫你检查")
    assert len(jobs()) == 1
    print("PASS LLM reminder calls, clarification, local time, delivery, negative requests, shift, cancel")
