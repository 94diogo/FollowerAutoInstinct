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

; (1.1) optional mod installed: 0 Follower Auto Equip, 1 Fuz Ro D'oh, 2 The Dragonborn's Bestiary, 3 SLOP Follower Framework
Bool Function ModInstalled(Int aiMod) global native

; (1.1.5) SLOP Follower Framework's own friendly fire protection is on (its SFF.ini): its followers follow it
Bool Function SffFriendly() global native

; the DLL says an ability line through here (ObjectReference.Say has no C++ entry point)
Function Say(Actor akActor, Topic akTopic) global
	If akActor && akTopic && !akActor.IsDead()
		akActor.Say(akTopic)
	EndIf
EndFunction

; (1.1.4) Growth page preview for a class with these weights (health, magicka, stamina; 6 in total): pairs of
; label and value, one per follower of that class ("Lydia (30)", "438 / 50 / 147", "-" for fixed stats);
; with none, "$FAI_GrowGain" and the gain at the player's level ("+193 / +0 / +97")
String[] Function GrowPreview(Int aiClass, Int aiHealth, Int aiMagicka, Int aiStamina) global native

; (1.2) skills by use. The names of the 18 skills in the game's order, in the game's language; per skill of an
; actor two values (the level: base + practice; the value now, with spells and gear); and whether the FAE is
; installed (then it raises the skills and the FAI's option is off)
String[] Function SkillNames() global native
Int[] Function SkillSheet(Actor akActor) global native
Bool Function SkillsByFae() global native
