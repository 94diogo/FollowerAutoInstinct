Scriptname FAI_Native Hidden
{Functions of FollowerAutoInstinct.dll (SKSE), plus Say, which the DLL calls.}

; current followers near the player (the DLL's list: teammates in the high process), the player not included
Actor[] Function GetFollowers() global native

; automatic class from the follower's skills (0 Tank .. 8 Spellsword), the FAE's rules
Int Function DetectClass(Actor akActor) global native

; the role the FAE (Follower Auto Equip) gives this follower right now (0 Tank .. 8 Spellsword), -1 if none
Int Function FaeRole(Actor akActor) global native

; DLL version, e.g. "0.1.0"
String Function GetVersion() global native

; "" or the name of the mod that already does targets and balance (Fight With Me / Paths): FAI's stay off
String Function GetBlocker() global native

; the DLL says an ability line through here (ObjectReference.Say has no C++ entry point)
Function Say(Actor akActor, Topic akTopic) global
	If akActor && akTopic && !akActor.IsDead()
		akActor.Say(akTopic)
	EndIf
EndFunction
